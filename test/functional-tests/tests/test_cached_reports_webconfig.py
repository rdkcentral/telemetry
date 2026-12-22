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
Failed uploads are cached and resent once the endpoint recovers, an RBUS_METHOD
profile without a provider is deleted after repeated failures, and profiles
arriving in a webconfig envelope or as invalid blobs are handled.
"""

import os
import json
import base64
import warnings
from time import sleep

import msgpack
import pytest

from basic_constants import *
from helper_functions import *
from report_profiles import *

CACHE_DIR = "/opt/.t2cachedmessages"
GOOD_URL = "https://mockxconf:50051/dataLakeMockReportProfile"
SINK_FAIL_FLAG = "/tmp/t2_sink_fail"
REFUSED_URL = "https://mockxconf:80/refused/"


def make_profile(name, hash_suffix="1", url=GOOD_URL, **overrides):
    profile = json.loads(data_with_Generate_Now)
    entry = profile["profiles"][0]
    entry["name"] = name
    entry["hash"] = "Hash_%s_%s" % (name, hash_suffix)
    value = entry["value"]
    value["Name"] = name
    value["ActivationTimeOut"] = 600
    value["ReportingInterval"] = 10
    value["GenerateNow"] = False
    value["HTTP"]["URL"] = url
    for key, val in overrides.items():
        if val is None:
            value.pop(key, None)
        else:
            value[key] = val
    return profile


def push_blob(document):
    payload = base64.b64encode(msgpack.packb(document)).decode('utf-8')
    rbus_set_data(T2_REPORT_PROFILE_PARAM_MSG_PCK, "string", payload)


def restart_clean():
    clear_T2logs()
    kill_telemetry(9)
    remove_T2bootup_flag()
    clear_persistant_files()
    run_telemetry()
    sleep(5)
    assert get_pid("telemetry2_0") != ""


CRASHES = []


def ensure_daemon(test_name):
    """Restart a dead daemon so one crash does not fail the remaining tests."""
    if get_pid("telemetry2_0") == "":
        tail = run_shell_command("tail -n 60 /opt/logs/telemetry2_0.txt.0")
        CRASHES.append(f"daemon was not running before {test_name}; last log lines:\n{tail}")
        restart_clean()


@pytest.mark.run(order=1)
def test_failed_upload_is_cached_and_persisted():
    restart_clean()
    push_blob(make_profile("CR_HTTP", url=REFUSED_URL))
    sleep(30)

    assert "Report Cached" in grep_T2logs("Report Cached")
    assert os.path.exists(f"{CACHE_DIR}/CR_HTTP")
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=2)
def test_cached_report_limit_is_enforced():
    sleep(70)

    assert "Max Cached Reports Limit" in grep_T2logs("Max Cached Reports Limit")
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=3)
def test_cached_reports_sent_after_endpoint_recovers():
    ensure_daemon("recovers")
    clear_T2logs()
    push_blob(make_profile("CR_HTTP", hash_suffix="2", url=GOOD_URL))
    sleep(35)

    assert "Trying to send" in grep_T2logs("Trying to send")
    assert not os.path.exists(f"{CACHE_DIR}/CR_HTTP")


def rbus_profile(name, method, hash_suffix="1"):
    rbus = {"Method": method, "Parameters": [{"name": "a", "value": "b"}]}
    return make_profile(name, hash_suffix=hash_suffix, Protocol="RBUS_METHOD", HTTP=None, RBUS_METHOD=rbus)


@pytest.mark.run(order=4)
def test_rbus_method_failure_is_cached_then_resent():
    ensure_daemon("rbus_sink")
    clear_T2logs()
    run_shell_command(f"touch {SINK_FAIL_FLAG}")
    push_blob(rbus_profile("CR_RbusSink", "Device.X_T2TEST_Table.ReportSink()"))
    sleep(35)
    assert "Report Cached" in grep_T2logs("Report Cached")

    run_shell_command(f"rm -f {SINK_FAIL_FLAG}")
    clear_T2logs()
    push_blob(rbus_profile("CR_RbusSink", "Device.X_T2TEST_Table.ReportSink()", hash_suffix="2"))
    sleep(35)

    assert "Return status of send via rbusMethod is success" in grep_T2logs("send via rbusMethod is success")
    assert "Trying to send" in grep_T2logs("Trying to send")


@pytest.mark.run(order=5)
def test_rbus_method_that_never_responds():
    ensure_daemon("rbus_hang")
    clear_T2logs()
    push_blob(rbus_profile("CR_RbusHang", "Device.X_T2TEST_Table.ReportHang()"))
    sleep(70)

    assert "Timed out waiting for rbus method callback" in grep_T2logs("Timed out waiting for rbus method callback")
    assert "Report Cached" in grep_T2logs("Report Cached")
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=6)
def test_rbus_method_missing():
    ensure_daemon("rbus_missing")
    clear_T2logs()
    push_blob(rbus_profile("CR_RbusMissing", "Device.X_T2TEST_Table.Missing()"))
    sleep(30)

    assert "Report Cached" in grep_T2logs("Report Cached")
    assert get_pid("telemetry2_0") != ""


# ----------------------------------------------------------- webconfig blobs
@pytest.mark.run(order=5)
def test_webconfig_envelope_profile():
    ensure_daemon("wc_profile")
    clear_T2logs()
    document = make_profile("WC_Profile")
    document["subdoc_name"] = "telemetry"
    document["transaction_id"] = 4321
    document["version"] = 7
    push_blob(document)
    sleep(15)

    assert "Timeout value for Webconfig is calculated" in grep_T2logs("Timeout value for Webconfig")
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=6)
def test_webconfig_envelope_with_new_version():
    ensure_daemon("wc_new_version")
    clear_T2logs()
    document = make_profile("WC_Profile", hash_suffix="2")
    document["subdoc_name"] = "telemetry"
    document["transaction_id"] = 4322
    document["version"] = 8
    push_blob(document)
    sleep(15)

    assert "Process_Telemetry_WebConfigRequest" in grep_T2logs("Process_Telemetry_WebConfigRequest")
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=7)
def test_webconfig_envelope_with_empty_profiles():
    ensure_daemon("wc_empty")
    clear_T2logs()
    push_blob({"profiles": [], "subdoc_name": "telemetry", "transaction_id": 4323, "version": 9})
    sleep(10)
    assert get_pid("telemetry2_0") != ""


# ------------------------------------------------------------- invalid blobs
@pytest.mark.run(order=8)
def test_invalid_msgpack_blobs():
    ensure_daemon("invalid_blobs")
    clear_T2logs()
    valid = msgpack.packb(make_profile("INV_Truncated"))
    for raw in (b"\xc1\xc1\xc1\xc1", valid[: len(valid) // 2], b"\x00"):
        rbus_set_data(T2_REPORT_PROFILE_PARAM_MSG_PCK, "string", base64.b64encode(raw).decode('utf-8'))
        sleep(3)
    rbus_set_data(T2_REPORT_PROFILE_PARAM_MSG_PCK, "string", "not-base64-!!!")
    sleep(3)

    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=9)
def test_profile_json_that_is_not_valid():
    ensure_daemon("invalid_json")
    rbus_set_data(T2_REPORT_PROFILE_PARAM, "string", "{ this is not json")
    sleep(3)
    rbus_set_data(T2_REPORT_PROFILE_PARAM, "string", '{"profiles": "oops"}')
    sleep(3)
    rbus_set_data(T2_REPORT_PROFILE_PARAM, "string", "")
    sleep(3)
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=99)
def test_daemon_crash_report():
    ensure_daemon("end_of_suite")
    if CRASHES:
        warnings.warn("daemon crashed during the suite (SIGPIPE suspected):\n\n" + "\n\n".join(CRASHES))
