####################################################################################
# If not stated otherwise in this file or this component's Licenses file the
# following copyright and licenses apply:
#
# Copyright 2024 RDK Management
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
####################################################################################

"""
DCM settings variants served by the mock XConf (loguploader3/4/5 differ in
check schedules, upload-on-reboot and null cron values), fetched on a fresh
start and switched between at runtime.
"""

import os
from time import sleep

import pytest

from basic_constants import *
from helper_functions import *

CONFIG_URL_PARAM = "Device.DeviceInfo.X_RDKCENTRAL-COM_RFC.Feature.Telemetry.ConfigURL"
DCM_URL = "https://mockxconf:50050/%s/getT2DCMSettings"
VARIANTS = ["loguploader3", "loguploader4", "loguploader5"]


def start_with(endpoint):
    clear_T2logs()
    kill_telemetry(9)
    remove_T2bootup_flag()
    clear_persistant_files()
    rbus_set_data(CONFIG_URL_PARAM, "string", DCM_URL % endpoint)
    run_telemetry()
    sleep(20)
    assert get_pid("telemetry2_0") != ""


def reload_config(endpoint):
    clear_T2logs()
    rbus_set_data(CONFIG_URL_PARAM, "string", DCM_URL % endpoint)
    kill_telemetry(12)
    sleep(15)
    assert get_pid("telemetry2_0") != ""


@pytest.mark.parametrize("endpoint", VARIANTS)
@pytest.mark.run(order=1)
def test_fresh_start_with_dcm_variant(endpoint):
    start_with(endpoint)

    assert "Config received successfully" in grep_T2logs("Config received successfully")
    assert "Failed to fetch updated configuration" in grep_T2logs("Failed to fetch updated configuration")
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=2)
def test_switch_between_dcm_variants_at_runtime():
    start_with("loguploader1")
    for endpoint in ["loguploader3", "loguploader5", "loguploader4", "loguploader2", "loguploader3", "loguploader1"]:
        reload_config(endpoint)
        assert "Config received successfully" in grep_T2logs("Config received successfully")


@pytest.mark.run(order=3)
def test_same_dcm_config_fetched_twice():
    reload_config("loguploader1")
    reload_config("loguploader1")
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=4)
def test_dcm_404_then_recovery():
    reload_config("loguploader404")
    assert "XConf Telemetry profile not set" in grep_T2logs("XConf Telemetry profile not set")
    reload_config("loguploader1")
    assert "Config received successfully" in grep_T2logs("Config received successfully")


@pytest.mark.run(order=5)
def test_dcm_restart_with_unreachable_config_url():
    kill_telemetry(15)
    for _ in range(30):
        if get_pid("telemetry2_0") == "":
            break
        sleep(1)
    assert get_pid("telemetry2_0") == ""

    clear_T2logs()
    remove_T2bootup_flag()
    rbus_set_data(CONFIG_URL_PARAM, "string", "https://mockxconf:80/unreachable/getT2DCMSettings")
    run_telemetry()
    sleep(20)
    assert get_pid("telemetry2_0") != ""
    assert "communication Failed" in grep_T2logs("communication Failed") or "curl" in grep_T2logs("curl")
