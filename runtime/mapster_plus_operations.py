"""Private operation facade; application-owned live context is checked per call.

Not an HTTP router or package authenticator. The shared host must supply its
verified loaded-extension context, never request-body/edition settings.
Processors are implementation details; host routes must call this facade.
"""
from ascent_core.packages import authorize_execution
if __package__:
    from . import caddx_cot, caddx_kmz, caddx_map_composite
else:
    import caddx_cot
    import caddx_kmz
    import caddx_map_composite

MANIFEST = dict(package_id='mapster-plus',version='0.1.1',kind='widget',
                family='mapster',requires_product='ascent-control-plus')


class MapsterPlusOperations:
    map_tile_error = caddx_map_composite.tiles.MapTileError

    def __init__(self, context_provider):
        if not callable(context_provider):
            raise TypeError('An application-owned live context provider is required.')
        self._context_provider = context_provider

    def _require(self):
        authorize_execution(MANIFEST, self._context_provider())

    def import_overlay(self, source, destination):
        self._require()
        return caddx_kmz.ingest_kmz_overlay(source, destination)

    def preview_grg(self, source):
        self._require()
        return caddx_map_composite.read_grg(source)

    def flatten_grg(self, base, source, destination, **options):
        self._require()
        return caddx_map_composite.flatten(base, source, destination, **options)

    def parse_event(self, data):
        self._require()
        return caddx_cot.parse_cot(data)
