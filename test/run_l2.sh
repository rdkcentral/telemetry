#!/bin/sh

####################################################################################
# If not stated otherwise in this file or this component's Licenses.txt file the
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

export top_srcdir=`pwd`
RESULT_DIR="/tmp/l2_test_report"
mkdir -p "$RESULT_DIR"

# ThreadSanitizer support (disabled by default, adds ~5-15x runtime overhead)
ENABLE_TSAN=false

if ! grep -q "LOG_PATH=/opt/logs/" /etc/include.properties; then
    echo "LOG_PATH=/opt/logs/" >> /etc/include.properties
fi

if ! grep -q "PERSISTENT_PATH=/opt/" /etc/include.properties; then
    echo "PERSISTENT_PATH=/opt/" >> /etc/include.properties
fi

gcc test/functional-tests/tests/app.c -o test/functional-tests/tests/t2_app -ltelemetry_msgsender -lt2utils
gcc test/functional-tests/tests/event_sender.c -o test/functional-tests/tests/event_sender -ltelemetry_msgsender -lt2utils

# Compile mock table provider for dataModelTable L2 tests
gcc -o test/functional-tests/tests/mock_table_provider test/functional-tests/tests/mock_table_provider.c \
    -I/usr/local/include -I/usr/local/include/rbus \
    -L/usr/local/lib -lrbus -lrbuscore -lrtMessage -lmsgpackc

# Start mock table provider in background (provides Device.X_T2TEST_Table.AccessPoint.{1,2,3}.*)
test/functional-tests/tests/mock_table_provider &
MOCK_TABLE_PROVIDER_PID=$!
sleep 2

# L2 line coverage (requires a build made with T2_COVERAGE_MODE=1)
COV_DIR="/tmp/l2_coverage"
if [ -n "$T2_COVERAGE_MODE" ]; then
    mkdir -p "$COV_DIR"
    lcov --zerocounters --directory "$top_srcdir"
    lcov --capture --initial --directory "$top_srcdir" --output-file "$COV_DIR/coverage_base.info"
fi

final_result=0
# removing --exitfirst flag as it is causing the test to exit after first failure
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/runs_as_daemon.json test/functional-tests/tests/test_runs_as_daemon.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/bootup_sequence.json test/functional-tests/tests/test_bootup_sequence.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/xconf_communications.json test/functional-tests/tests/test_xconf_communications.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/msg_packet.json test/functional-tests/tests/test_multiprofile_msgpacket.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/datamodeltable.json test/functional-tests/tests/test_datamodeltable.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/event_cache.json test/functional-tests/tests/test_event_cache.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/msgpack_datamodeltable.json test/functional-tests/tests/test_msgpack_datamodeltable.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/backup_logs_sync.json test/functional-tests/tests/test_backup_logs_sync.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/profile_variants.json test/functional-tests/tests/test_profile_variants.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/cached_reports_webconfig.json test/functional-tests/tests/test_cached_reports_webconfig.py || final_result=1
pytest -v --json-report --json-report-summary --json-report-file $RESULT_DIR/xconf_variants.json test/functional-tests/tests/test_xconf_variants.py || final_result=1

# Stop mock table provider
kill $MOCK_TABLE_PROVIDER_PID 2>/dev/null

if [ -n "$T2_COVERAGE_MODE" ]; then
    lcov --capture --directory "$top_srcdir" --output-file "$COV_DIR/coverage_test.info"
    lcov --add-tracefile "$COV_DIR/coverage_base.info" --add-tracefile "$COV_DIR/coverage_test.info" \
         --output-file "$COV_DIR/coverage_merged.info"
    # Scope: all of source/ except source/test
    lcov --extract "$COV_DIR/coverage_merged.info" "$top_srcdir/source/*" --output-file "$COV_DIR/coverage_src.info"
    lcov --remove "$COV_DIR/coverage_src.info" "$top_srcdir/source/test/*" --output-file "$COV_DIR/coverage.info"
    lcov --list "$COV_DIR/coverage.info" > "$COV_DIR/coverage_summary.txt"
    genhtml "$COV_DIR/coverage.info" --output-directory "$COV_DIR/html" --title "Telemetry L2 Coverage"
    echo "L2 coverage summary: $COV_DIR/coverage_summary.txt"
    tail -n 3 "$COV_DIR/coverage_summary.txt"
fi

if [ $final_result -ne 0 ]; then
    echo "Some tests failed. Please check the JSON reports in $RESULT_DIR for details."
else
    echo "All tests passed successfully."
fi

# ThreadSanitizer: rebuild with TSan and re-run the tests to collect race reports.
# Tests above ran against the normal (fast) binary for correctness (final_result).
# TSan adds ~5-15x slowdown which may break timing-sensitive tests, so TSan test
# pass/fail is ignored — we only care about the race detection output.
if [ "$ENABLE_TSAN" = true ]; then
    echo ""
    echo "=== Rebuilding with ThreadSanitizer for race detection ==="
    autoreconf --install
    ./configure --enable-tsan
    make clean
    make
    make install
    echo "TSan-instrumented build complete."

    export TSAN_OPTIONS="halt_on_error=0 second_deadlock_stack=1 history_size=4 log_path=$RESULT_DIR/tsan.log"

    # Re-run a subset of tests against the TSan-instrumented binary to exercise
    # threaded code paths (profile processing, signal handling, report generation).
    # Pass/fail is ignored; only TSan log output matters.
    #
    # We skip test_xconf_communications (~10min without TSan, up to 2.5h with TSan)
    # as it primarily exercises HTTP retry logic with less thread coverage.
    # To run TSan against ALL suites, uncomment the xconf line below:
    #   timeout $TSAN_TEST_TIMEOUT pytest -v test/functional-tests/tests/test_xconf_communications.py || true
    #
    # Timeout guards against potential deadlocks from signal-unsafe calls
    # (sig_handler -> T2Log -> malloc can deadlock under TSan interceptors).
    # Longest remaining suite is multiprofile_msgpacket (~6min without TSan,
    # up to ~90min with TSan overhead). 1800s (30min) allows ample headroom.
    # If enabling xconf_communications (~10min normal), increase to 3600.
    TSAN_TEST_TIMEOUT=1800
    echo ""
    echo "=== Running tests with TSan-instrumented binary (pass/fail ignored, ${TSAN_TEST_TIMEOUT}s timeout per suite) ==="
    timeout $TSAN_TEST_TIMEOUT pytest -v test/functional-tests/tests/test_runs_as_daemon.py || true
    timeout $TSAN_TEST_TIMEOUT pytest -v test/functional-tests/tests/test_bootup_sequence.py || true
    timeout $TSAN_TEST_TIMEOUT pytest -v test/functional-tests/tests/test_multiprofile_msgpacket.py || true
    # Allow TSan log files to flush
    sleep 2

    # Report TSan findings (only telemetry source files, not external dependencies)
    tsan_files=$(find "$RESULT_DIR" -name "tsan.log*" -size +0c 2>/dev/null)
    if [ -n "$tsan_files" ]; then
        echo ""
        echo "=== ThreadSanitizer Report (telemetry source only) ==="
        total_warnings=0
        for f in $tsan_files; do
            # Filter to only show warnings involving telemetry source files
            telemetry_warnings=$(grep -A 20 "WARNING: ThreadSanitizer:" "$f" 2>/dev/null | grep -c "L2_CONTAINER_SHARED_VOLUME/source/" 2>/dev/null) || telemetry_warnings=0
            if [ "$telemetry_warnings" -gt 0 ]; then
                echo ""
                echo "--- $f ---"
                # Print only SUMMARY lines that reference telemetry source
                grep "SUMMARY: ThreadSanitizer:" "$f" 2>/dev/null | grep "L2_CONTAINER_SHARED_VOLUME/source/" | sort -u
                count=$(grep "SUMMARY: ThreadSanitizer:" "$f" 2>/dev/null | grep -c "L2_CONTAINER_SHARED_VOLUME/source/" 2>/dev/null) || count=0
                total_warnings=$((total_warnings + count))
            fi
        done
        echo ""
        echo "=== TSan Summary: $total_warnings telemetry-specific warning(s) ==="
        echo "Full logs (including external deps): $RESULT_DIR/tsan.log*"
    else
        echo ""
        echo "=== ThreadSanitizer: No data races detected ==="
    fi
fi

exit $final_result
