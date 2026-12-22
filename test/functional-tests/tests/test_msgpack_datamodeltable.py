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
dataModelTable profile variants pushed as msgpack and JSON, covering index
ranges, duplicates, nested tables and malformed table definitions.
Requires mock_table_provider (Device.X_T2TEST_Table.AccessPoint.{1,2,3}).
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

TABLE_REF = "Device.X_T2TEST_Table.AccessPoint."
LOG_PROFILE_ENABLE = "Successfully enabled profile :"


def tomsgpack(profile_dict):
    return base64.b64encode(msgpack.packb(profile_dict)).decode('utf-8')


def make_profile(name, table_items):
    profile = json.loads(data_datamodeltable_wildcard)
    profile["profiles"][0]["name"] = name
    profile["profiles"][0]["hash"] = "Hash_" + name
    value = profile["profiles"][0]["value"]
    value["Name"] = name
    value["ReportingInterval"] = 10
    value["Parameter"] = [value["Parameter"][0]] + table_items
    return profile


def table(index=None, params=None, reference=TABLE_REF):
    item = {"type": "dataModelTable"}
    if reference is not None:
        item["reference"] = reference
    if index is not None:
        item["index"] = index
    if params is not None:
        item["Parameter"] = params
    return item


def leaf(reference):
    return {"type": "dataModel", "reference": reference}


def restart_daemon():
    clear_T2logs()
    kill_telemetry(9)
    remove_T2bootup_flag()
    clear_persistant_files()
    run_telemetry()
    sleep(3)


def push(profile, as_msgpack):
    if as_msgpack:
        rbus_set_data(T2_REPORT_PROFILE_PARAM_MSG_PCK, "string", tomsgpack(profile))
    else:
        rbus_set_data(T2_REPORT_PROFILE_PARAM, "string", json.dumps(profile))
    sleep(15)
    assert get_pid("telemetry2_0") != "", "telemetry2_0 crashed on dataModelTable profile"


STANDARD_LEAVES = [leaf("SSID"), leaf("Status"), leaf("Enable")]


@pytest.mark.run(order=1)
def test_restart_for_table_tests():
    restart_daemon()
    assert get_pid("telemetry2_0") != ""


@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=2)
def test_table_index_list_and_range(as_msgpack):
    restart_daemon()
    profile = make_profile("DT_Range_" + str(as_msgpack), [table("1, 2-3 , 2, 99, 300, -1", STANDARD_LEAVES)])
    push(profile, as_msgpack)
    assert LOG_PROFILE_ENABLE in grep_T2logs(LOG_PROFILE_ENABLE)
    assert "Device.X_T2TEST_Table.AccessPoint" in grep_T2logs("Device.X_T2TEST_Table.AccessPoint")


@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=3)
def test_table_wildcard(as_msgpack):
    restart_daemon()
    profile = make_profile("DT_Wild_" + str(as_msgpack), [table(None, STANDARD_LEAVES)])
    push(profile, as_msgpack)
    assert LOG_PROFILE_ENABLE in grep_T2logs(LOG_PROFILE_ENABLE)


@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=4)
def test_table_nested(as_msgpack):
    nested = table(None, [leaf("Name"), leaf("Value")], reference="Properties.")
    nested_indexed = table("1", [leaf("Name")], reference="Entries.")
    params = STANDARD_LEAVES + [nested, nested_indexed]
    restart_daemon()
    profile = make_profile("DT_Nested_" + str(as_msgpack), [table("1", params)])
    push(profile, as_msgpack)
    assert LOG_PROFILE_ENABLE in grep_T2logs(LOG_PROFILE_ENABLE)


@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=5)
def test_table_multiple_tables_in_profile(as_msgpack):
    restart_daemon()
    profile = make_profile("DT_Multi_" + str(as_msgpack), [
        table("1", [leaf("SSID")]),
        table(None, [leaf("Status")]),
        table("2-3", [leaf("Enable")]),
    ])
    push(profile, as_msgpack)
    assert LOG_PROFILE_ENABLE in grep_T2logs(LOG_PROFILE_ENABLE)


# Malformed table definitions must be rejected without crashing the daemon
@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=6)
def test_table_missing_reference(as_msgpack):
    restart_daemon()
    profile = make_profile("DT_NoRef_" + str(as_msgpack), [table("1", STANDARD_LEAVES, reference=None)])
    push(profile, as_msgpack)


@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=7)
def test_table_missing_parameter_list(as_msgpack):
    restart_daemon()
    profile = make_profile("DT_NoParams_" + str(as_msgpack), [table("1", None)])
    push(profile, as_msgpack)


@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=8)
def test_table_empty_reference(as_msgpack):
    restart_daemon()
    profile = make_profile("DT_EmptyRef_" + str(as_msgpack), [table("1", STANDARD_LEAVES, reference="")])
    push(profile, as_msgpack)


@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=9)
def test_table_invalid_children(as_msgpack):
    children = [
        {"type": "dataModel"},
        {"reference": "SSID"},
        {"type": "unknownType", "reference": "Status"},
        leaf("Enable"),
    ]
    restart_daemon()
    profile = make_profile("DT_BadKids_" + str(as_msgpack), [table("1", children)])
    push(profile, as_msgpack)


@pytest.mark.parametrize("as_msgpack", [True, False], ids=["msgpack", "json"])
@pytest.mark.run(order=10)
def test_table_overlong_reference_and_index(as_msgpack):
    long_ref = "Device." + "A" * 300 + "."
    restart_daemon()
    profile = make_profile("DT_Long_" + str(as_msgpack), [
        table("1", STANDARD_LEAVES, reference=long_ref),
        table("1," * 60 + "2", STANDARD_LEAVES),
        table("abc", STANDARD_LEAVES),
    ])
    push(profile, as_msgpack)


# A table definition pushed again with changed content replaces the profile
@pytest.mark.run(order=11)
def test_table_profile_update():
    restart_daemon()
    name = "DT_Update"
    first = make_profile(name, [table("1", [leaf("SSID")])])
    push(first, True)
    second = copy.deepcopy(first)
    second["profiles"][0]["hash"] = "Hash_DT_Update_v2"
    second["profiles"][0]["value"]["Parameter"][1] = table(None, STANDARD_LEAVES)
    push(second, True)
    assert LOG_PROFILE_ENABLE in grep_T2logs(LOG_PROFILE_ENABLE)
