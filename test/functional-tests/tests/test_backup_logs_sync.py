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
Previous-logs report after a reboot: a profile persisted on disk together with
its saved seek map is reported on start, and the grep over PreviousLogs waits
for the backup_logs sentinel.
"""

import os
import json
import base64
from time import sleep

import msgpack
import pytest

from basic_constants import *
from helper_functions import *
from report_profiles import *

BACKUP_FLAG = "/tmp/.backup_logs_done"
PREVLOGS_DONE_FLAG = "/tmp/.telemetry_prevlogs_done"
PREV_LOGS_DIR = "/opt/logs/PreviousLogs"
SEEK_DIR = "/opt/.t2seekmap"


def tomsgpack(json_string):
    return base64.b64encode(msgpack.packb(json.loads(json_string))).decode('utf-8')


def persistent_profile():
    profile = json.loads(data_for_persistence)
    profile["profiles"][0]["value"]["ActivationTimeOut"] = 3600
    profile["profiles"][0]["value"]["ReportingInterval"] = 600
    return json.dumps(profile)


def stop_gracefully():
    kill_telemetry(15)
    for _ in range(30):
        if get_pid("telemetry2_0") == "":
            break
        sleep(1)
    assert get_pid("telemetry2_0") == ""


def prepare_reboot_state():
    """Run a profile long enough to persist it and its seek map, then stop."""
    kill_telemetry(9)
    remove_T2bootup_flag()
    clear_persistant_files()
    run_shell_command(f"rm -f {BACKUP_FLAG} {PREVLOGS_DONE_FLAG}")
    os.makedirs("/opt/logs", exist_ok=True)
    os.makedirs(PREV_LOGS_DIR, exist_ok=True)
    run_shell_command("echo 'This log file is for previous logs' > /opt/logs/session0.txt")
    run_shell_command(f"echo 'This log file is for previous logs' > {PREV_LOGS_DIR}/session0.txt")
    clear_T2logs()
    run_telemetry()
    sleep(5)

    rbus_set_data(T2_REPORT_PROFILE_PARAM_MSG_PCK, "string", tomsgpack(persistent_profile()))
    sleep(20)
    stop_gracefully()
    assert os.path.isdir(SEEK_DIR)
    assert run_shell_command(f"ls {SEEK_DIR}") != ""


def reboot(delay_then_create_sentinel=None):
    """Simulate a reboot: first-boot flags cleared, persisted data kept."""
    remove_T2bootup_flag()
    run_shell_command(f"rm -f {PREVLOGS_DONE_FLAG} /tmp/.t2bootup")
    clear_T2logs()
    run_telemetry()
    if delay_then_create_sentinel is not None:
        sleep(delay_then_create_sentinel)
        run_shell_command(f"touch {BACKUP_FLAG}")


@pytest.mark.run(order=1)
def test_previous_logs_sentinel_already_present():
    prepare_reboot_state()
    run_shell_command(f"touch {BACKUP_FLAG}")
    reboot()
    sleep(25)

    assert "Previous Seek is enabled" in grep_T2logs("Previous Seek is enabled")
    assert "already present" in grep_T2logs("already present")
    assert os.path.exists(PREVLOGS_DONE_FLAG)
    assert get_pid("telemetry2_0") != ""


@pytest.mark.run(order=2)
def test_previous_logs_waits_for_sentinel_created_late():
    stop_gracefully()
    run_shell_command(f"rm -f {BACKUP_FLAG}")
    reboot(delay_then_create_sentinel=8)
    sleep(25)

    assert "Waiting up to" in grep_T2logs("Waiting up to")
    assert "backup_logs sentinel created" in grep_T2logs("backup_logs sentinel created")
    assert os.path.exists(PREVLOGS_DONE_FLAG)


@pytest.mark.run(order=3)
def test_previous_logs_sentinel_timeout():
    stop_gracefully()
    run_shell_command(f"rm -f {BACKUP_FLAG}")
    reboot()
    sleep(80)

    assert "sentinel not present after" in grep_T2logs("sentinel not present after")
    assert os.path.exists(PREVLOGS_DONE_FLAG)
    assert get_pid("telemetry2_0") != ""
