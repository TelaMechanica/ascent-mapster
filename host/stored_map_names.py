"""Presentation-only package labels established by a streamed receiver digest.

One bounded background reader; no receiver mutation, active-map state or
deployment ownership. Metadata descriptions and package filenames stay distinct.
"""
import re
import threading
import time


class PackageNames:
    def __init__(self):
        self._lock = threading.Lock()
        self._results = {}
        self._retry_after = {}
        self._worker = None

    @staticmethod
    def _key(binding, row):
        return (binding, row.get('id'), row.get('token'))

    def enrich(self, binding, catalog, packages, read_digest, current):
        candidates = {}
        for package in packages:
            digest, size, name = package.get('sha256'), package.get('bytes'), package.get('name')
            if (isinstance(digest, str) and re.fullmatch('[0-9a-f]{64}', digest)
                    and isinstance(size, int) and not isinstance(size, bool) and size > 0
                    and isinstance(name, str) and name):
                candidates.setdefault(size, {}).setdefault(digest, set()).add(name)
        with self._lock:
            rows, pending = [], []
            for original in catalog.get('maps', []):
                row = dict(original)
                key = self._key(binding, row)
                result = self._results.get(key)
                if key in self._retry_after and time.monotonic() >= self._retry_after[key]:
                    self._results.pop(key, None)
                    self._retry_after.pop(key, None)
                    result = None
                if result and result.get('package_sha256'):
                    names = sorted(candidates.get(row.get('bytes'), {}).get(result['package_sha256'], set()))
                    result = dict(package_sha256=result['package_sha256'], package_name_state='unknown')
                    if names:
                        result.update(package_name_state='verified', package_names=names,
                                      package_name=' / '.join(names), package_name_source='receiver digest matches local package manifest')
                if result is None and row.get('bytes') in candidates:
                    result = {'package_name_state': 'identifying'}
                    pending.append((key, dict(row), candidates[row['bytes']]))
                row.update(result or {'package_name_state': 'unknown'})
                rows.append(row)
            if pending and (self._worker is None or not self._worker.is_alive()):
                self._worker = threading.Thread(target=self._read, daemon=True,
                    name='stored-map-package-name', args=(pending, read_digest, current))
                self._worker.start()
            # Even a different target's pending job has a deadline. Its next
            # completed read cannot label this target; the next poll can start it.
            return dict(catalog, maps=rows,
                        naming_pending=any(r.get('package_name_state') == 'identifying' for r in rows))

    def _read(self, work, read_digest, current):
        deadline = time.monotonic() + 90.0
        for key, row, candidates in work:
            result = {'package_name_state': 'unknown'}
            retry = False
            try:
                remaining = deadline - time.monotonic()
                if remaining <= 0 or not current():
                    raise ValueError('Package identification was invalidated')
                digest = read_digest(row, min(75.0, remaining))
                if not isinstance(digest, str) or not re.fullmatch('[0-9a-f]{64}', digest):
                    raise ValueError('Invalid checksum')
                names = sorted(candidates.get(digest, set()))
                if not current():
                    raise ValueError('The selected receiver changed')
                result['package_sha256'] = digest
                if names:
                    result = dict(package_name_state='verified', package_names=names,
                                  package_name=' / '.join(names), package_sha256=digest,
                                  package_name_source='receiver digest matches local package manifest')
            except Exception:
                retry = True  # Revisit on a later page read, never spin/retry the device now.
            with self._lock:
                self._results[key] = result
                if retry:
                    self._retry_after[key] = time.monotonic() + 15.0
                while len(self._results) > 64:
                    old = next(iter(self._results))
                    self._results.pop(old)
                    self._retry_after.pop(old, None)

    def wait(self, timeout=2):
        """Bounded test/diagnostic join; HTTP reads never wait on package hashing."""
        worker = self._worker
        if worker:
            worker.join(timeout)
