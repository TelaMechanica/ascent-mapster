"""Dependency failures must precede parsing, file access and output writes."""
from pathlib import Path
from unittest.mock import patch
import pytest
from ascent_core.packages import Context, PackageError, PLUS, PLUS_PROVIDER
import mapster_plus_operations as operations


def upgraded():
    return Context('0.43.44',verified_extensions=frozenset({PLUS}),loaded_providers=frozenset({PLUS_PROVIDER}))


@pytest.mark.parametrize('context',[Context('0.43.44'),
    Context('0.43.44',verified_extensions=frozenset({PLUS})),
    Context('0.43.44',loaded_providers=frozenset({PLUS_PROVIDER}))])
@pytest.mark.parametrize('method,args',[('import_overlay',('missing.kmz','output')),
    ('preview_grg',('missing.kmz',)),('flatten_grg',('base','missing.kmz','output')),
    ('parse_event',(b'invalid',))])
def test_missing_application_upgrade_is_refused_before_processors(context,method,args):
    facade=operations.MapsterPlusOperations(lambda:context)
    with (patch.object(operations.caddx_kmz,'ingest_kmz_overlay',side_effect=AssertionError('file access')),
          patch.object(operations.caddx_map_composite,'read_grg',side_effect=AssertionError('file access'))):
        with pytest.raises(PackageError) as error:getattr(facade,method)(*args)
    assert error.value.code=='APPLICATION_UPGRADE_REQUIRED'


def test_extension_loss_is_rechecked_after_successful_call(tmp_path):
    state={'context':upgraded()}
    facade=operations.MapsterPlusOperations(lambda:state['context'])
    source=tmp_path/'input.kml';destination=tmp_path/'imported'
    source.write_text('<kml><Document><name>Synthetic</name><Placemark><Point><coordinates>1,2</coordinates></Point></Placemark></Document></kml>')
    assert facade.import_overlay(source,destination)['feature_count']==1
    before={p.name:p.read_bytes() for p in destination.iterdir()}
    state['context']=Context('0.43.44')
    with pytest.raises(PackageError):facade.import_overlay(source,destination)
    assert {p.name:p.read_bytes() for p in destination.iterdir()}==before


def test_enabled_event_parser_and_dependency_failure_are_distinct():
    facade=operations.MapsterPlusOperations(upgraded)
    with pytest.raises(operations.caddx_cot.CotError):facade.parse_event(b'invalid')


def test_context_cannot_be_an_edition_label_or_request_body():
    with pytest.raises(TypeError):operations.MapsterPlusOperations({'edition':'plus'})
