"""Tests for the configuration module (defaults + load/write round-trips)."""

import json
import os
import threading


def test_defaults_present():
    import config

    assert config.conf["appname"] == "driveboardapp"
    assert isinstance(config.conf["network_port"], int)
    assert len(config.conf["workspace"]) == 3
    # conf_defaults is a snapshot mirroring the live defaults at import time.
    assert config.conf_defaults["network_port"] == config.conf["network_port"]


def test_userconfigurable_keys_are_real_conf_keys():
    import config

    for key in config.userconfigurable:
        assert key in config.conf, f"{key} documented but missing from conf"


def test_load_creates_default_config_file(isolated_config):
    config = isolated_config
    config.load("")  # empty name -> config.json, auto-created
    expected = os.path.join(config.conf["confdir"], "config.json")
    assert os.path.exists(expected)
    with open(expected) as fp:
        data = json.load(fp)
    # Only user-configurable keys are written out.
    for key in data:
        assert key in config.userconfigurable
    assert "users" not in data  # security-sensitive, never serialized


def test_load_applies_user_overrides(isolated_config):
    config = isolated_config
    path = os.path.join(config.conf["confdir"], "config.testcfg.json")
    with open(path, "w") as fp:
        json.dump({"feedrate": 1234, "grid_mm": 25}, fp)

    config.load("testcfg")
    assert config.conf["feedrate"] == 1234
    assert config.conf["grid_mm"] == 25


def test_load_ignores_non_userconfigurable_keys(isolated_config):
    config = isolated_config
    before_port = config.conf["network_port"]
    path = os.path.join(config.conf["confdir"], "config.evil.json")
    with open(path, "w") as fp:
        # network_port is NOT user-configurable; must be ignored on load.
        json.dump({"network_port": 9999, "feedrate": 4321}, fp)

    config.load("evil")
    assert config.conf["network_port"] == before_port
    assert config.conf["feedrate"] == 4321


def test_write_config_fields_round_trip(isolated_config):
    config = isolated_config
    # load() exits if a named config file is missing, so seed it first.
    path = os.path.join(config.conf["confdir"], "config.rt.json")
    with open(path, "w") as fp:
        json.dump({}, fp)
    config.load("rt")  # establishes configpath
    config.write_config_fields({"feedrate": 777})
    with open(config.configpath) as fp:
        data = json.load(fp)
    assert data["feedrate"] == 777


def test_concurrent_config_updates_are_not_lost(isolated_config):
    config = isolated_config
    path = os.path.join(config.conf["confdir"], "config.concurrent.json")
    with open(path, "w") as fp:
        json.dump({}, fp)
    config.load("concurrent")

    threads = [
        threading.Thread(target=config.write_config_fields, args=({f"field_{i}": i},))
        for i in range(20)
    ]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()

    with open(path) as fp:
        data = json.load(fp)
    assert data == {f"field_{i}": i for i in range(20)}


def test_load_applies_users_and_network_host(isolated_config):
    # editable in the file only, never through the /config route
    config = isolated_config
    path = os.path.join(config.conf["confdir"], "config.login.json")
    with open(path, "w") as fp:
        json.dump({"users": {"op": "s3cret"}, "network_host": "127.0.0.1"}, fp)

    config.load("login")
    assert config.conf["users"] == {"op": "s3cret"}
    assert config.conf["network_host"] == "127.0.0.1"


def test_file_only_keys_stay_out_of_the_api(isolated_config):
    config = isolated_config
    for key in config.fileconfigurable:
        assert key not in config.userconfigurable


def test_safety_defaults():
    import config

    assert config.conf_defaults["require_homing"] is True
    assert config.conf_defaults["pause_on_interlock"] is True
    assert config.conf_defaults["require_xhr_header"] is True
    assert config.conf_defaults["home_on_startup"] is False
    for key in ("require_homing", "pause_on_interlock", "require_xhr_header"):
        assert key in config.userconfigurable


def test_load_applies_firmware_and_serial_port(isolated_config):
    # the variant sets interlock polarity and homing direction
    config = isolated_config
    path = os.path.join(config.conf["confdir"], "config.gecko.json")
    with open(path, "w") as fp:
        json.dump({"firmware": "driveboardusbgecko", "serial_port": "COM7"}, fp)

    config.load("gecko")
    assert config.conf["firmware"] == "driveboardusbgecko"
    assert config.conf["serial_port"] == "COM7"


def test_load_refuses_an_unknown_firmware_variant(isolated_config):
    import pytest

    config = isolated_config
    path = os.path.join(config.conf["confdir"], "config.typo.json")
    with open(path, "w") as fp:
        json.dump({"firmware": "driveboardusbgeko"}, fp)

    with pytest.raises(SystemExit):
        config.load("typo")
