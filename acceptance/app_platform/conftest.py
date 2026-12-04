"""应用平台验收项目的 pytest 钩子:按设备清单参数化 + 事件落证据。

平台插件提供 composition_root/event_sink;这里只做两件项目侧的事:
把每个已注册设备类型展开成 fixture,以及每条用例结束后把设备事件写进证据。
"""
from __future__ import annotations

import pytest

from testplatform.application.event_relay import drain_device_events
from testplatform.cases import case_of
from testplatform.composition.root import TEST_INVALID_PREFIX, UpstreamFault
from testplatform.config.loader import load_device_config
from testplatform.config.manifest import parse_manifest
from testplatform.drivers.registry import registered_types


@pytest.fixture(autouse=True)
def _drain_device_events_after_test(composition_root, event_sink, request):
    yield
    if not [name for name in request.node.fixturenames if name in set(registered_types())]:
        return
    events = drain_device_events(composition_root.all_drivers(), event_sink)
    composition_root.record_evidence(identity=case_of(request.node), events=events)


def _device_ids_of_type(config: pytest.Config, device_type: str) -> list[str]:
    manifest = parse_manifest(load_device_config(config.getoption("--device-config")))
    return list(manifest.ids_of_type(device_type))


def pytest_generate_tests(metafunc: pytest.Metafunc) -> None:
    for device_type in registered_types():
        if device_type in metafunc.fixturenames or f"{device_type}_id" in metafunc.fixturenames:
            metafunc.parametrize(
                device_type, _device_ids_of_type(metafunc.config, device_type), indirect=True
            )


def _make_type_fixture(device_type: str):
    def _driver(request, composition_root):
        try:
            return composition_root.get_ready(request.param)
        except UpstreamFault as exc:
            pytest.skip(f"{TEST_INVALID_PREFIX}{exc}")

    return pytest.fixture(name=device_type)(_driver)


def _make_type_id_fixture(device_type: str):
    def _device_id(request):
        return request.getfixturevalue(device_type).device.id

    return pytest.fixture(name=f"{device_type}_id")(_device_id)


for _device_type in registered_types():
    globals()[_device_type] = _make_type_fixture(_device_type)
    globals()[f"{_device_type}_id"] = _make_type_id_fixture(_device_type)
del _device_type
