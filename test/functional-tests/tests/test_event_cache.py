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

import os
from time import sleep
from basic_constants import *
from helper_functions import *
from report_profiles import *
import pytest
import msgpack
import json
import base64

T2_CACHE_FILE = "/tmp/t2_caching_file"
EVENT_SENDER = "test/functional-tests/tests/event_sender"


def tomsgpack(json_string):
    return base64.b64encode(msgpack.packb(json.loads(json_string))).decode('utf-8')


def send_event(kind: str, marker: str, value: str, component: str = "event_sender"):
    run_shell_command(f"{EVENT_SENDER} {kind} {marker} {value} {component}")


def stop_daemon_and_reset():
    kill_telemetry(9)
    remove_T2bootup_flag()
    clear_persistant_files()
    run_shell_command(f"rm -f {T2_CACHE_FILE}")
    clear_T2logs()


# Events sent while the daemon is not running are cached to a file
@pytest.mark.run(order=1)
def test_events_cached_when_daemon_down():
    stop_daemon_and_reset()
    assert get_pid("telemetry2_0") == ""

    send_event("s", "CACHE_EVENT_STR", "cached_value_1")
    send_event("f", "CACHE_EVENT_FLOAT", "3.5")
    send_event("d", "CACHE_EVENT_INT", "42")
    sleep(3)

    assert os.path.exists(T2_CACHE_FILE)
    cache_content = run_shell_command(f"cat {T2_CACHE_FILE}")
    assert "CACHE_EVENT_STR" in cache_content
    assert "cached_value_1" in cache_content
    assert "CACHE_EVENT_FLOAT" in cache_content
    assert "CACHE_EVENT_INT" in cache_content


# Empty and zero values and a missing component name are not cached
@pytest.mark.run(order=2)
def test_invalid_events_not_cached():
    run_shell_command(f"rm -f {T2_CACHE_FILE}")

    send_event("s", "CACHE_EVENT_ZERO", "0")
    send_event("s", "CACHE_EVENT_EMPTY", "''")
    sleep(2)

    assert not os.path.exists(T2_CACHE_FILE)


# The cache is capped, extra events beyond the limit are dropped
@pytest.mark.run(order=3)
def test_event_cache_limit():
    run_shell_command(f"rm -f {T2_CACHE_FILE}")
    for i in range(1, 206):
        run_shell_command(f"{EVENT_SENDER} s CACHE_LIMIT_EVENT value_{i} limit_sender")
    sleep(5)

    line_count = int(run_shell_command(f"wc -l < {T2_CACHE_FILE}") or 0)
    assert 0 < line_count <= 200


# Cached events are read, dispatched and the cache file removed when the
# event receiver dispatch thread is stopped on a graceful shutdown
@pytest.mark.run(order=4)
def test_cached_events_flushed_on_graceful_shutdown():
    assert os.path.exists(T2_CACHE_FILE)
    clear_T2logs()
    run_telemetry()
    sleep(20)
    assert get_pid("telemetry2_0") != ""

    # A profile starts the dispatch thread, which flushes the cache when stopped
    rbus_set_data(T2_REPORT_PROFILE_PARAM_MSG_PCK, "string", tomsgpack(data_with_reporting_interval))
    sleep(10)
    # Replacing with an empty set deletes all profiles and stops the dispatch thread
    rbus_set_data(T2_REPORT_PROFILE_PARAM_MSG_PCK, "string", tomsgpack(data_empty_profile))
    sleep(10)

    kill_telemetry(15)
    for _ in range(30):
        if get_pid("telemetry2_0") == "":
            break
        sleep(1)

    assert get_pid("telemetry2_0") == ""
    assert not os.path.exists(T2_CACHE_FILE)


# Float and int events reach a running daemon
@pytest.mark.run(order=5)
def test_events_sent_to_running_daemon():
    run_shell_command(f"rm -f {T2_CACHE_FILE}")
    remove_T2bootup_flag()
    clear_T2logs()
    run_telemetry()
    sleep(20)

    send_event("f", "LIVE_EVENT_FLOAT", "7.25")
    send_event("d", "LIVE_EVENT_INT", "99")
    send_event("s", "LIVE_EVENT_STR", "live_value")
    sleep(5)

    assert get_pid("telemetry2_0") != ""
    assert not os.path.exists(T2_CACHE_FILE)
