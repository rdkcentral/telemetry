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
Profile variants for the upload protocol, request URI parameters, JSON encoding
and parameter definitions, pushed as both msgpack and JSON. Malformed variants
must be rejected or tolerated without crashing the daemon.
"""

import json
import base64
import copy
from time import sleep

import msgpack
import pytest

from basic_constants import *
from helper_functions import *
from report_profiles import *

BASE_HTTP = {
    "URL": "https://mockxconf:50051/dataLakeMock/",
    "Compression": "None",
    "Method": "POST",
    "RequestURIParameter": [{"Name": "reportName", "Reference": "Profile.Name"}],
}
FORMATS = pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])


def make_profile(name, **overrides):
    profile = json.loads(data_with_Generate_Now)
    entry = profile["profiles"][0]
    entry["name"] = name
    entry["hash"] = "Hash_" + name
    value = entry["value"]
    value["Name"] = name
    value["ActivationTimeOut"] = 300
    for key, val in overrides.items():
        if val is None:
            value.pop(key, None)
        else:
            value[key] = val
    return profile


def http(**changes):
    section = copy.deepcopy(BASE_HTTP)
    for key, val in changes.items():
        if val is None:
            section.pop(key, None)
        else:
            section[key] = val
    return section


def push(profile, as_msgpack, wait=12):
    if as_msgpack:
        payload = base64.b64encode(msgpack.packb(profile)).decode('utf-8')
        rbus_set_data(T2_REPORT_PROFILE_PARAM_MSG_PCK, "string", payload)
    else:
        rbus_set_data(T2_REPORT_PROFILE_PARAM, "string", json.dumps(profile))
    sleep(wait)
    assert get_pid("telemetry2_0") != "", "telemetry2_0 crashed"


@pytest.mark.run(order=1)
def test_restart_for_profile_variants():
    clear_T2logs()
    kill_telemetry(9)
    remove_T2bootup_flag()
    clear_persistant_files()
    run_telemetry()
    sleep(5)
    assert get_pid("telemetry2_0") != ""


# ---------------------------------------------------------------- HTTP section
@FORMATS
@pytest.mark.run(order=2)
def test_upload_connection_refused(as_msgpack):
    profile = make_profile("UP_Refused_%d" % as_msgpack, HTTP=http(URL="https://mockxconf:80/refused/"))
    push(profile, as_msgpack, wait=20)
    assert "cJSON Report" in grep_T2logs("cJSON Report")


@FORMATS
@pytest.mark.run(order=3)
def test_upload_404_response(as_msgpack):
    profile = make_profile("UP_404_%d" % as_msgpack, HTTP=http(URL="https://mockxconf:50051/doesnotexist/"))
    push(profile, as_msgpack, wait=20)
    assert "cJSON Report" in grep_T2logs("cJSON Report")


@FORMATS
@pytest.mark.run(order=4)
def test_invalid_upload_urls_rejected(as_msgpack):
    for idx, url in enumerate(["http://mockxconf:50051/plain/", "", "ftp://mockxconf/x", "https://", "not a url"]):
        profile = make_profile("UP_BadURL_%d_%d" % (as_msgpack, idx), HTTP=http(URL=url))
        push(profile, as_msgpack, wait=3)


@FORMATS
@pytest.mark.run(order=5)
def test_request_uri_parameters(as_msgpack):
    params = [
        {"Name": "reportName", "Reference": "Profile.Name"},
        {"Name": "model", "Reference": "Device.DeviceInfo.ModelName"},
        {"Reference": "Device.DeviceInfo.UpTime"},
        {"Name": "skipped", "Reference": ""},
        {"Name": "noreference"},
        {"Name": "hash", "Reference": "Profile.Hash"},
    ]
    profile = make_profile("UP_URIParams_%d" % as_msgpack, HTTP=http(RequestURIParameter=params))
    push(profile, as_msgpack)
    assert "cJSON Report" in grep_T2logs("cJSON Report")


@FORMATS
@pytest.mark.run(order=6)
def test_http_without_uri_parameters(as_msgpack):
    profile = make_profile("UP_NoURIParams_%d" % as_msgpack, HTTP=http(RequestURIParameter=None))
    push(profile, as_msgpack)


@FORMATS
@pytest.mark.run(order=7)
def test_unknown_compression_and_method(as_msgpack):
    profile = make_profile("UP_Comp_%d" % as_msgpack, HTTP=http(Compression="gzip", Method="PUT"))
    push(profile, as_msgpack)


# -------------------------------------------------------------- RBUS_METHOD
@FORMATS
@pytest.mark.run(order=8)
def test_rbus_method_protocol(as_msgpack):
    rbus = {
        "Method": "Device.X_T2TEST_Table.Missing()",
        "Parameters": [{"name": "arg1", "value": "val1"}, {"name": "arg2", "value": "val2"}, {"name": "noval"}],
    }
    profile = make_profile("UP_Rbus_%d" % as_msgpack, Protocol="RBUS_METHOD", HTTP=None, RBUS_METHOD=rbus)
    push(profile, as_msgpack, wait=15)
    assert "cJSON Report" in grep_T2logs("cJSON Report")


@FORMATS
@pytest.mark.run(order=9)
def test_rbus_method_without_parameters(as_msgpack):
    rbus = {"Method": "Device.X_T2TEST_Table.Missing()"}
    profile = make_profile("UP_RbusNoParam_%d" % as_msgpack, Protocol="RBUS_METHOD", HTTP=None, RBUS_METHOD=rbus)
    push(profile, as_msgpack, wait=15)


@FORMATS
@pytest.mark.run(order=10)
def test_unknown_protocol(as_msgpack):
    profile = make_profile("UP_BadProto_%d" % as_msgpack, Protocol="CARRIER_PIGEON")
    push(profile, as_msgpack, wait=5)


# ------------------------------------------------------------ JSON encoding
@FORMATS
@pytest.mark.parametrize("report_format", ["NameValuePair", "ObjectHierarchy", "Bogus"])
@pytest.mark.parametrize("timestamp", ["None", "Unix-Epoch", "ISO-8601", "Bogus"])
@pytest.mark.run(order=11)
def test_json_encoding_variants(as_msgpack, report_format, timestamp):
    enc = {"ReportFormat": report_format, "ReportTimestamp": timestamp}
    name = "EN_%d_%s_%s" % (as_msgpack, report_format, timestamp)
    push(make_profile(name, JSONEncoding=enc), as_msgpack, wait=8)


@FORMATS
@pytest.mark.run(order=12)
def test_missing_encoding_sections(as_msgpack):
    push(make_profile("EN_None_%d" % as_msgpack, JSONEncoding=None), as_msgpack, wait=5)
    push(make_profile("EN_NoType_%d" % as_msgpack, EncodingType="XML"), as_msgpack, wait=5)
    push(make_profile("EN_NoTypeKey_%d" % as_msgpack, EncodingType=None), as_msgpack, wait=5)


# ---------------------------------------------------------------- parameters
@FORMATS
@pytest.mark.run(order=13)
def test_parameter_definition_variants(as_msgpack):
    params = [
        {"type": "dataModel", "name": "SUB_PARAM", "reference": "Device.DeviceInfo.X_RDKCENTRAL-COM.IUI.Version",
         "method": "subscribe", "reportTimestamp": "Unix-Epoch", "use": "accumulate"},
        {"type": "dataModel", "reference": "Device.DeviceInfo.UpTime", "reportEmpty": True},
        {"type": "dataModel", "name": "NO_REF"},
        {"type": "event", "eventName": "VARIANT_EVENT", "component": "sysint", "use": "count"},
        {"type": "event", "eventName": "VARIANT_EVENT_TS", "component": "sysint",
         "reportTimestamp": "Unix-Epoch", "use": "accumulate"},
        {"type": "event", "component": "sysint"},
        {"type": "grep", "marker": "VARIANT_GREP_EOF", "search": "any", "logFile": "core_log.txt", "firstSeekFromEOF": 1},
        {"type": "grep", "marker": "VARIANT_GREP_BADEOF", "search": "any", "logFile": "core_log.txt", "firstSeekFromEOF": "x"},
        {"type": "grep", "marker": "VARIANT_GREP_REGEX", "search": "value=", "logFile": "core_log.txt",
         "regex": "value=(\\d+)", "trim": True, "reportTimestamp": "Unix-Epoch"},
        {"type": "grep", "marker": "VARIANT_GREP_TOP", "search": "top", "logFile": "top_log.txt", "use": "absolute"},
        {"type": "unknownType", "marker": "X"},
        {"marker": "NO_TYPE"},
    ]
    profile = make_profile("PM_Variants_%d" % as_msgpack, Parameter=params)
    run_shell_command("echo 'value=42 any top' >> /opt/logs/core_log.txt")
    push(profile, as_msgpack, wait=15)
    assert "cJSON Report" in grep_T2logs("cJSON Report")


@FORMATS
@pytest.mark.run(order=14)
def test_profile_without_parameters(as_msgpack):
    push(make_profile("PM_Empty_%d" % as_msgpack, Parameter=[]), as_msgpack, wait=6)
    push(make_profile("PM_NoKey_%d" % as_msgpack, Parameter=None), as_msgpack, wait=6)


@FORMATS
@pytest.mark.run(order=15)
def test_reporting_timing_variants(as_msgpack):
    adjustments = [{"ReportOnUpdate": True, "FirstReportingInterval": 5, "MaxUploadLatency": 3000}]
    push(make_profile("TM_Adjust_%d" % as_msgpack, ReportingInterval=10, GenerateNow=False,
                      ReportingAdjustments=adjustments), as_msgpack, wait=15)
    push(make_profile("TM_TimeRef_%d" % as_msgpack, ReportingInterval=10, GenerateNow=False,
                      TimeReference="2023-01-25T13:47:00Z"), as_msgpack, wait=15)
    push(make_profile("TM_BadTimeRef_%d" % as_msgpack, ReportingInterval=10, GenerateNow=False,
                      TimeReference="yesterday"), as_msgpack, wait=5)
    push(make_profile("TM_ZeroInterval_%d" % as_msgpack, ReportingInterval=0, GenerateNow=False), as_msgpack, wait=5)
    push(make_profile("TM_NegInterval_%d" % as_msgpack, ReportingInterval=-5, GenerateNow=False), as_msgpack, wait=5)
