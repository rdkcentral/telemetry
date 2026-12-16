/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2019 RDK Management
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
*/

#include <stdbool.h>
#include <malloc.h>
#include <string.h>
#include <signal.h>
#include <ctype.h>
#include <cjson/cJSON.h>

#include "profilexconf.h"
#include "reportprofiles.h"
#include "t2eventreceiver.h"
#include "t2markers.h"
#include "t2log_wrapper.h"
#include "busInterface.h"
#include "curlinterface.h"
#include "scheduler.h"
#include "persistence.h"
#include "vector.h"
#include "dcautil.h"
#include "t2parserxconf.h"
#include "legacyutils.h"

#define T2REPORT_HEADER "T2"
#define T2REPORT_HEADERVAL  "1.0"
#define DEFAULT_FIRST_REPORT_INT 0

#define MAX_TIME_INFO_LEN  35

static bool initialized = false;
static ProfileXConf *singleProfile = NULL;
/**
 * xconfProfileLock: Protects singleProfile pointer and reportThreadExits flag.
 * Kept as mutex (not rwlock) because pthread_cond_wait requires pthread_mutex_t.
 * Lock hierarchy: L0 (same level as profileListLock in profile.c).
 */
static pthread_mutex_t xconfProfileLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t reuseThread;
static bool reportThreadExits = false;

static bool isAbortTriggered = false ;
static bool isOnDemandReport = false ;

static bool isEmptySubscriberValue(const char *value)
{
    if(value == NULL)
    {
        return true;
    }
    if(strncmp(value, "NULL", sizeof("NULL")) == 0)
    {
        return true;
    }
    while(*value != '\0' && isspace((unsigned char) * value))
    {
        value++;
    }
    return (*value == '\0');
}

#ifdef GTEST_ENABLE
#define sendReportOverHTTP __wrap_sendReportOverHTTP
#define sendCachedReportsOverHTTP __wrap_sendCachedReportsOverHTTP
#endif

static char *getTimeStamp (void)
{
    char *timeStamp;
    timeStamp = malloc(MAX_TIME_INFO_LEN);
    if (timeStamp)
    {
        time_t timeObj = time(NULL);
        struct tm *tmInfo = gmtime(&timeObj);
        // Format -  yyyy-mm-dd hh:mm:ss
        if (strftime(timeStamp, MAX_TIME_INFO_LEN, "%F %H:%M:%S", tmInfo) == 0)
        {
            free(timeStamp);
            timeStamp = NULL;
        }
    }

    return timeStamp;
}

static void freeConfig(void *data)
{
    if(data != NULL)
    {
        Config *config = (Config *)data;

        if(config->name)
        {
            free(config->name);
        }
        if(config->configData)
        {
            free(config->configData);
        }

        free(config);
    }
}

static void publishReportUploadStatusForResult(T2ERROR ret)
{
    pthread_mutex_lock(&xconfProfileLock);
    bool localIsOnDemandReport = isOnDemandReport;
    bool localIsAbortTriggered = isAbortTriggered;
    isAbortTriggered = false;
    pthread_mutex_unlock(&xconfProfileLock);

    if(!localIsOnDemandReport)
    {
        return;
    }

    if(ret == T2ERROR_FAILURE)
    {
        publishReportUploadStatus(localIsAbortTriggered ? "ABORTED" : "FAILURE");
    }
    else
    {
        publishReportUploadStatus("SUCCESS");
    }
}

static void freeProfileXConf()
{
    if(singleProfile != NULL)
    {
        if(singleProfile->name)
        {
            free(singleProfile->name);
        }
        if(singleProfile->protocol)
        {
            free(singleProfile->protocol);
        }
        if(singleProfile->encodingType)
        {
            free(singleProfile->encodingType);
        }
        if(singleProfile->t2HTTPDest)
        {
            free(singleProfile->t2HTTPDest->URL);
            free(singleProfile->t2HTTPDest);
        }
        if(singleProfile->eMarkerList)
        {
            Vector_Destroy(singleProfile->eMarkerList, freeEMarker);
        }
        if(singleProfile->gMarkerList)
        {
            Vector_Destroy(singleProfile->gMarkerList, freeGMarker);
        }
        if(singleProfile->topMarkerList)
        {
            Vector_Destroy(singleProfile->topMarkerList, freeGMarker);
        }
        if(singleProfile->paramList)
        {
            Vector_Destroy(singleProfile->paramList, freeParam);
        }

        if(singleProfile->jsonReportObj)
        {
            cJSON_Delete(singleProfile->jsonReportObj);
            singleProfile->jsonReportObj = NULL;
        }

        // Data elements from this list is copied in new profile. So do not destroy the vector
        if(singleProfile->cachedReportList)
        {
            free(singleProfile->cachedReportList);
            singleProfile->cachedReportList = NULL;
        }
        if(singleProfile->grepSeekProfile)
        {
            freeGrepSeekProfile(singleProfile->grepSeekProfile);
        }
        pthread_mutex_destroy(&singleProfile->reportInProgressMutex);
        pthread_cond_destroy(&singleProfile->reportInProgressCond);
        free(singleProfile);
        singleProfile = NULL;
    }
}

static T2ERROR initJSONReportXconf(cJSON** jsonObj, cJSON **valArray)
{
    *jsonObj = cJSON_CreateObject();
    if(*jsonObj == NULL)
    {
        T2Error("Failed to create cJSON object\n");
        return T2ERROR_FAILURE;
    }

    cJSON_AddItemToObject(*jsonObj, "searchResult", *valArray = cJSON_CreateArray());

    cJSON *arrayItem = NULL;
    char *currenTime ;

    arrayItem = cJSON_CreateObject();
    cJSON_AddStringToObject(arrayItem, T2REPORT_HEADER, T2REPORT_HEADERVAL);
    cJSON_AddItemToArray(*valArray, arrayItem);

    arrayItem = cJSON_CreateObject();
    // For Comcast platforms, requirement from field triage to be a fixed string instead of actual profile name .
#if defined(_LG_OFW_)
    cJSON_AddStringToObject(arrayItem, "Profile", singleProfile->name);
#elif defined(ENABLE_RDKB_SUPPORT)
    cJSON_AddStringToObject(arrayItem, "Profile", "RDKB");
#elif defined(ENABLE_RDKC_SUPPORT)
    cJSON_AddStringToObject(arrayItem, "Profile", "RDKC");
#else
    cJSON_AddStringToObject(arrayItem, "Profile", "RDKV");
#endif
    cJSON_AddItemToArray(*valArray, arrayItem);

    currenTime = getTimeStamp();
    arrayItem = cJSON_CreateObject( );
    if (NULL != currenTime)
    {
        cJSON_AddStringToObject(arrayItem, "Time", currenTime);
        free(currenTime);
        currenTime = NULL;
    }
    else
    {
        cJSON_AddStringToObject(arrayItem, "Time", "Unknown");
    }
    cJSON_AddItemToArray(*valArray, arrayItem);

    return T2ERROR_SUCCESS;
}

static void* CollectAndReportXconf(void* data)
{
    (void) data;// To fix compiler warning

    /* Set reportThreadExits flag under mutex to prevent data race with
     * ProfileXConf_notifyTimeout which reads this flag under xconfProfileLock.
     */
    pthread_mutex_lock(&xconfProfileLock);
    reportThreadExits = true;
    pthread_mutex_unlock(&xconfProfileLock);

    do
    {
        /* CRITICAL SECTION START: Acquire xconfProfileLock to check/access singleProfile */
        pthread_mutex_lock(&xconfProfileLock);

        T2Info("%s while Loop -- START \n", __FUNCTION__);
        if(singleProfile == NULL)
        {
            T2Error("%s is called with empty profile, profile reload might be in-progress, skip the request\n", __FUNCTION__);
            goto reportXconfThreadEnd;
        }

        ProfileXConf* profile = singleProfile;

        /* Set reportInProgress flag to prevent concurrent report generation
         * and profile deletion while we're working. This must be done under
         * xconfProfileLock to prevent races with ProfileXConf_notifyTimeout() and
         * ProfileXConf_delete().
         */
        profile->reportInProgress = true;

        Vector *profileParamVals = NULL;
        cJSON *valArray = NULL;
        char* jsonReport = NULL;
        char* customLogPath = NULL;
        bool checkRotated = true;

        int count = profile->grepSeekProfile->execCounter;
        T2Debug("CollectAndReportXconf count = %d\n", count);

        struct timespec startTime;
        struct timespec endTime;
        struct timespec elapsedTime;



        T2ERROR ret = T2ERROR_FAILURE;
        if(profile->name != NULL)
        {
            T2Info("%s ++in profileName : %s\n", __FUNCTION__, profile->name);
        }

        /* CRITICAL: Release xconfProfileLock before potentially blocking operations.
         * Report generation involves:
         *
         * Holding xconfProfileLock during these operations blocks ALL other XCONF profile
         * operations (timeouts, updates, deletions, marker events) system-wide,
         * causing the telemetry system to hang.
         *
         * We can safely release xconfProfileLock here because:
         * 1. We've already checked singleProfile is valid
         * 2. We use profile->reportInProgress to prevent concurrent reports
         * 3. Profile deletion waits for reportInProgress to be false
         * 4. We'll re-acquire xconfProfileLock before updating shared state
         */
        pthread_mutex_unlock(&xconfProfileLock);
        /* CRITICAL SECTION END - xconfProfileLock released, other threads can now proceed */

        int clockReturn = 0;
        clockReturn = clock_gettime(CLOCK_MONOTONIC, &startTime);
        if(profile->encodingType != NULL && !strcmp(profile->encodingType, "JSON"))
        {
            if(T2ERROR_SUCCESS != initJSONReportXconf(&profile->jsonReportObj, &valArray))
            {
                T2Error("Failed to initialize JSON Report\n");
                /* Re-acquire xconfProfileLock before updating profile state.
                 * CRITICAL: Keep xconfProfileLock locked before goto because reportXconfThreadEnd
                 * calls pthread_cond_wait which requires the mutex to be locked.
                 */
                pthread_mutex_lock(&xconfProfileLock);
                if(singleProfile == profile)
                {
                    profile->reportInProgress = false;
                }
                goto reportXconfThreadEnd;
            }

#ifdef PERSIST_LOG_MON_REF
            if(profile->checkPreviousSeek)
            {
                cJSON *arrayItem = NULL;
                arrayItem = cJSON_CreateObject();
                cJSON_AddStringToObject(arrayItem, PREVIOUS_LOG, PREVIOUS_LOGS_VAL);
                cJSON_AddItemToArray(valArray, arrayItem);
                customLogPath = PREVIOUS_LOGS_PATH;
                profile->bClearSeekMap = true;
                checkRotated = false;
                T2Debug("Adding Previous Logs Header to JSON report\n");
            }
#endif

            if(profile->paramList != NULL && Vector_Size(profile->paramList) > 0)
            {
                profileParamVals = getProfileParameterValues(profile->paramList, count);
                T2Info("Fetch complete for TR-181 Object/Parameter Values for parameters \n");
                if(profileParamVals != NULL)
                {
                    encodeParamResultInJSON(valArray, profile->paramList, profileParamVals, NULL);
                }
                Vector_Destroy(profileParamVals, freeProfileValues);
            }
            if(profile->topMarkerList != NULL && Vector_Size(profile->topMarkerList) > 0)
            {
                processTopPattern(profile->name, profile->topMarkerList, count);
                T2Info("Top markers report is completed\n");
                encodeTopResultInJSON(valArray, profile->topMarkerList);
            }
            if(profile->gMarkerList != NULL && Vector_Size(profile->gMarkerList) > 0)
            {
                getGrepResults(&(profile->grepSeekProfile), profile->gMarkerList, profile->bClearSeekMap, checkRotated, customLogPath); // Passing 4th argument as true to check rotated logs only in case of single profile
                T2Info("Grep complete for %lu markers \n", (unsigned long)Vector_Size(profile->gMarkerList));
                encodeGrepResultInJSON(valArray, profile->gMarkerList);
            }

            dcaFlagReportCompleation();

            /* CRITICAL: Re-acquire xconfProfileLock to safely access eMarkerList.
             * External components can call t2_event_s() which modifies eMarkerList
             * via ProfileXConf_storeMarkerEvent(). We must hold xconfProfileLock during
             * event marker encoding to prevent race conditions.
             * This is safe because encoding is quick (~milliseconds), unlike HTTP
             * upload which can take 30+ seconds.
             */
            pthread_mutex_lock(&xconfProfileLock);
            if(singleProfile == profile && profile->eMarkerList != NULL && Vector_Size(profile->eMarkerList) > 0)
            {
                encodeEventMarkersInJSON(valArray, profile->eMarkerList);
            }

            profile->grepSeekProfile->execCounter += 1;
            T2Info("Xconf Profile Execution Count = %d\n", profile->grepSeekProfile->execCounter);
            pthread_mutex_unlock(&xconfProfileLock);

            ret = prepareJSONReport(profile->jsonReportObj, &jsonReport);
            destroyJSONReport(profile->jsonReportObj);
            profile->jsonReportObj = NULL;
            clockReturn |= clock_gettime(CLOCK_MONOTONIC, &endTime);
            if(clockReturn)
            {
                T2Warning("Failed to get time from clock_gettime()");
            }
            else
            {
                T2Info("%s Xconf Profile Processing Time in seconds : %ld\n", profile->name, (long)(endTime.tv_sec - startTime.tv_sec));
            }

            if(ret != T2ERROR_SUCCESS)
            {
                T2Error("Unable to generate report for : %s\n", profile->name);
                /* Re-acquire xconfProfileLock before updating profile state.
                 * CRITICAL: Keep xconfProfileLock locked before goto because reportXconfThreadEnd
                 * calls pthread_cond_wait which requires the mutex to be locked.
                 */
                pthread_mutex_lock(&xconfProfileLock);
                if(singleProfile == profile)
                {
                    profile->reportInProgress = false;
                }
                goto reportXconfThreadEnd;
            }
            long size = strlen(jsonReport);
            T2Info("cJSON Report = %s\n", jsonReport);
            T2Info("Report Size = %ld\n", size);
            if(profile->isUpdated)
            {
                T2Info("Profile is udpated, report is cached to send with updated Profile TIMEOUT\n");
                T2Debug("Vector list size = %lu\n",  (unsigned long) Vector_Size(profile->cachedReportList));
                if(profile->cachedReportList != NULL && Vector_Size(profile->cachedReportList) >= MAX_CACHED_REPORTS)
                {
                    while(Vector_Size(profile->cachedReportList) > MAX_CACHED_REPORTS)
                    {
                        int pos = Vector_Size(profile->cachedReportList);
                        T2Info("Max Cached Reports Limit Exceeded, Removing the extra reports\n");
                        char *extraCachedreport =  (char*) Vector_At(profile->cachedReportList, (pos - 1));
                        Vector_RemoveItem(profile->cachedReportList, (void*) extraCachedreport, NULL);
                        free(extraCachedreport);
                    }
                    T2Info("Max Cached Reports Limit Reached, Overwriting third recent report\n");
                    char *thirdCachedReport = (char*) Vector_At(profile->cachedReportList, MAX_CACHED_REPORTS - 3);
                    Vector_RemoveItem(profile->cachedReportList, (void*) thirdCachedReport, NULL);
                    free(thirdCachedReport);
                }
                // Before caching the report, add "REPORT_TYPE": "CACHED"
                // tagReportAsCached(&jsonReport);
                Vector_PushBack(profile->cachedReportList, strdup(jsonReport));
                /* Re-acquire xconfProfileLock before updating profile state.
                 * CRITICAL: Keep xconfProfileLock locked before goto because reportXconfThreadEnd
                 * calls pthread_cond_wait which requires the mutex to be locked.
                 */
                pthread_mutex_lock(&xconfProfileLock);
                if(singleProfile == profile)
                {
                    profile->reportInProgress = false;
                }
                /* CID 187010: Dereference before null check */
                free(jsonReport);
                jsonReport = NULL;
                T2Debug("%s --out\n", __FUNCTION__);
                goto reportXconfThreadEnd;
            }
            if(size > DEFAULT_MAX_REPORT_SIZE)
            {
                T2Warning("Report size is exceeding the max limit : %d\n", DEFAULT_MAX_REPORT_SIZE);
            }
#ifdef PERSIST_LOG_MON_REF
            if(profile->checkPreviousSeek)
            {
                srand(size + 1);
                int random_sleep = (int) rand() % 50;
                sleep(random_sleep + 1);
                // reducing the MAX sleep value from 100 -> 50 seconds to avoid conflict with regular execution
                T2Info("This is a Previous Logs Report sleep randomly for 1-50 sec\n");
            }
#endif
            if(profile->protocol != NULL && strcmp(profile->protocol, "HTTP") == 0)
            {
                // If a terminate is initiated, do not attempt to upload report
                if(isAbortTriggered)
                {
                    T2Info("On-demand report upload has been aborted. Skip report upload \n");
                    ret = T2ERROR_FAILURE ;
                }
                else
                {
                    T2Debug("Abort upload is not yet set.\n");
                    ret = sendReportOverHTTP(profile->t2HTTPDest->URL, jsonReport);
                }

#ifdef PERSIST_LOG_MON_REF
                if(profile->saveSeekConfig)
                {
                    saveSeekConfigtoFile(profile->name, profile->grepSeekProfile);
                }
                if(profile->checkPreviousSeek)
                {
                    T2Info("Previous Logs report is sent clear the previousSeek flag\n");
                    profile->checkPreviousSeek = false;
                    customLogPath = NULL;
                    profile->bClearSeekMap = false;
                }
#endif

                if(ret == T2ERROR_FAILURE)
                {
                    if(profile->cachedReportList != NULL && Vector_Size(profile->cachedReportList) >= MAX_CACHED_REPORTS)
                    {
                        while(Vector_Size(profile->cachedReportList) > MAX_CACHED_REPORTS)
                        {
                            int pos = Vector_Size(profile->cachedReportList);
                            T2Info("Max Cached Reports Limit Exceeded, Removing the extra reports\n");
                            char *extraCachedreport =  (char*) Vector_At(profile->cachedReportList, (pos - 1));
                            Vector_RemoveItem(profile->cachedReportList, (void*) extraCachedreport, NULL);
                            free(extraCachedreport);
                        }
                        T2Info("Max Cached Reports Limit Reached, Overwriting third recent report\n");
                        char *thirdCachedReport = (char*) Vector_At(profile->cachedReportList, MAX_CACHED_REPORTS - 3);
                        Vector_RemoveItem(profile->cachedReportList, (void*) thirdCachedReport, NULL);
                        free(thirdCachedReport);
                    }
                    // Before caching the report, add "REPORT_TYPE": "CACHED"
                    tagReportAsCached(&jsonReport);
                    Vector_PushBack(profile->cachedReportList, strdup(jsonReport));

                    T2Info("Report Cached, No. of reportes cached = %lu\n", (unsigned long)Vector_Size(profile->cachedReportList));
                    // Save messages from cache to a file in persistent location.
                    saveCachedReportToPersistenceFolder(profile->name, profile->cachedReportList);
                }
                else if(profile->cachedReportList != NULL && Vector_Size(profile->cachedReportList) > 0)
                {
                    T2Info("Trying to send  %lu cached reports\n", (unsigned long)Vector_Size(profile->cachedReportList));
                    ret = sendCachedReportsOverHTTP(profile->t2HTTPDest->URL, profile->cachedReportList);
                    if(ret == T2ERROR_SUCCESS)
                    {
                        // Do not get misleaded by function name. Call is to delete the directory for storing cached reports
                        removeProfileFromDisk(CACHED_MESSAGE_PATH, profile->name);
                    }
                }
            }
            else
            {
                T2Error("Unsupported report send protocol : %s\n", profile->protocol);
            }
        }
        else
        {
            T2Error("Unsupported encoding format : %s\n", profile->encodingType);
        }
# ifdef PERSIST_LOG_MON_REF
        if(T2ERROR_SUCCESS == saveSeekConfigtoFile(profile->name, profile->grepSeekProfile))
        {
            T2Info("Successfully saved grep config to file for profile: %s\n", profile->name);
        }
        else
        {
            T2Warning("Failed to save grep config to file for profile: %s\n", profile->name);
        }
#endif
        clockReturn |= clock_gettime(CLOCK_MONOTONIC, &endTime);
        if (clockReturn)
        {
            T2Warning("Failed to get time from clock_gettime()");
        }
        else
        {
            getLapsedTime(&elapsedTime, &endTime, &startTime);
            T2Info("Elapsed Time for : %s = %lu.%lu (Sec.NanoSec)\n", profile->name, (unsigned long)elapsedTime.tv_sec, elapsedTime.tv_nsec);
        }

        if(jsonReport)
        {
            free(jsonReport);
            jsonReport = NULL;
        }

        // Notify status of upload in case of on demand report upload.
        publishReportUploadStatusForResult(ret);

        /* CRITICAL SECTION START: Re-acquire xconfProfileLock before updating profile state.
         * pthread_cond_wait requires us to hold xconfProfileLock, so we acquire it here
         * and hold it through the state update and into the cond_wait.
         */
        pthread_mutex_lock(&xconfProfileLock);
        if(singleProfile == profile)
        {
            profile->reportInProgress = false;
        }
reportXconfThreadEnd :
        T2Info("%s while Loop -- END \n", __FUNCTION__);
        /* CRITICAL: Check wait condition in a loop to handle spurious wakeups.
         * pthread_cond_wait can wake up spuriously without an actual signal. We must verify the actual
         * condition (timeout notification pending) before proceeding.
         *
         * Wait while: profile exists AND no timeout pending AND not shutting down.
         * Exit loop when: timeout arrives (reportInProgress=true) OR shutdown (initialized=false).
         *
         * pthread_cond_wait atomically releases xconfProfileLock while waiting.
         * When signaled or spuriously woken, it re-acquires xconfProfileLock before returning.
         */
        while(singleProfile && !singleProfile->reportInProgress && initialized)
        {
            pthread_cond_wait(&reuseThread, &xconfProfileLock);
        }
        /* After cond_wait loop exits, we hold xconfProfileLock again. Release it before
         * the next loop iteration (which will re-acquire it).
         */
        pthread_mutex_unlock(&xconfProfileLock);
    }
    while(initialized);

    /* Thread is exiting. We don't hold xconfProfileLock here, so acquire it to
     * update the reportThreadExits flag, then release it.
     */
    pthread_mutex_lock(&xconfProfileLock);
    reportThreadExits = false;
    pthread_mutex_unlock(&xconfProfileLock);

    T2Info("%s --out exiting the CollectAndReportXconf thread \n", __FUNCTION__);
    return NULL;
}

T2ERROR ProfileXConf_init(bool checkPreviousSeek)
{
    (void) checkPreviousSeek; // To fix compiler warning
    T2Debug("%s ++in\n", __FUNCTION__);
    if(!initialized)
    {
        Vector *configList = NULL;
        Config *config = NULL;

        initialized = true;
        /* Initialize condition variable at module init to prevent race where
         * ProfileXConf_notifyTimeout signals before CollectAndReportXconf initializes it.
         */
        if(pthread_cond_init(&reuseThread, NULL) != 0)
        {
            T2Error("%s Condition variable init has failed\n", __FUNCTION__);
            initialized = false;
            return T2ERROR_FAILURE;
        }
        Vector_Create(&configList);
        fetchLocalConfigs(XCONFPROFILE_PERSISTENCE_PATH, configList);

        if(Vector_Size(configList) > 1) // This is to address corner cases where if multiple configs are saved, we ignore them and wait for new config.
        {
            T2Info("Found multiple saved profiles, removing all from the disk and waiting for updated configuration\n");
            clearPersistenceFolder(XCONFPROFILE_PERSISTENCE_PATH);
        }
        else if(Vector_Size(configList) == 1)
        {
            config = Vector_At(configList, 0);
            ProfileXConf *profile = 0;
            T2Debug("Processing config with name : %s\n", config->name);
            T2Debug("Config Size = %lu\n", (unsigned long)strlen(config->configData));
            if(T2ERROR_SUCCESS == processConfigurationXConf(config->configData, &profile))
            {
#ifdef PERSIST_LOG_MON_REF
                if(checkPreviousSeek && profile->grepSeekProfile && loadSavedSeekConfig(profile->name, profile->grepSeekProfile) == T2ERROR_SUCCESS && firstBootStatus())
                {
                    profile->checkPreviousSeek = true;
                }
                else
                {
                    profile->checkPreviousSeek = false;
                }
#else
                profile->checkPreviousSeek = false;
#endif

                if(T2ERROR_SUCCESS == ProfileXConf_set(profile))
                {
                    T2Info("Successfully set new profile: %s\n", profile->name);

#ifdef PERSIST_LOG_MON_REF
                    if(profile->checkPreviousSeek)
                    {
                        T2Info("Previous Seek is enabled so generate the Xconf report \n");
                        // Trigger a xconf report if previous seek is enabled and valid.
                        ProfileXConf_notifyTimeout(true, false);
                    }
#endif
                    populateCachedReportList(profile->name, profile->cachedReportList);
                }
                else
                {
                    T2Error("Failed to set new profile: %s\n", profile->name);
                }
            }
        }
        Vector_Destroy(configList, freeConfig);
    }
    T2Debug("%s --out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

T2ERROR ProfileXConf_uninit()
{
    T2Debug("%s ++in\n", __FUNCTION__);
    if(!initialized || !singleProfile)
    {
        T2Info("profile list is not initialized yet, ignoring\n");
        return T2ERROR_SUCCESS;
    }
    initialized = false;

    /* Wake the report thread (if it exists) and join it before cleanup.
     * The thread may be in one of two states:
     *   (a) reportInProgress=true  — actively generating a report
     *   (b) reportInProgress=false — idle in pthread_cond_wait(&reuseThread)
     * In both cases we must signal and join; otherwise case (b) would skip
     * the join, and freeProfileXConf + pthread_cond_destroy would destroy
     * resources the sleeping thread still references (undefined behavior). */
    pthread_mutex_lock(&xconfProfileLock);
    if(reportThreadExits)
    {
        pthread_cond_signal(&reuseThread);
        pthread_mutex_unlock(&xconfProfileLock);
        pthread_join(singleProfile->reportThread, NULL);
        pthread_mutex_lock(&xconfProfileLock);
        singleProfile->reportInProgress = false;
        T2Info("Report thread joined, releasing profile memory\n");
    }
    freeProfileXConf();
    pthread_mutex_unlock(&xconfProfileLock);

    /* Destroy condition variable at module uninit, after all threads are stopped.
     * xconfProfileLock is statically initialized (PTHREAD_MUTEX_INITIALIZER) and
     * does not need to be destroyed — destroying it would leave it invalid if
     * the module were ever re-initialized in the same process. */
    pthread_cond_destroy(&reuseThread);
    T2Debug("%s --out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

T2ERROR ProfileXConf_set(ProfileXConf *profile)
{
    T2Debug("%s ++in\n", __FUNCTION__);

    T2ERROR ret = T2ERROR_FAILURE;

    pthread_mutex_lock(&xconfProfileLock);

    if(!singleProfile)
    {
        singleProfile = profile;
        /* reportInProgress is protected by xconfProfileLock (already held) */
        singleProfile->reportInProgress = false;
        size_t emIndex = 0;
        EventMarker *eMarker = NULL;
        for(; emIndex < Vector_Size(singleProfile->eMarkerList); emIndex++)
        {
            eMarker = (EventMarker *)Vector_At(singleProfile->eMarkerList, emIndex);
            addT2EventMarker(eMarker->markerName, eMarker->compName, singleProfile->name, eMarker->skipFreq);
        }

        /* Release xconfProfileLock before calling scheduler API to avoid potential
         * blocking while holding the mutex. Scheduler operations may involve
         * timer management and other operations that shouldn't block profile access.
         */
        pthread_mutex_unlock(&xconfProfileLock);

        if(registerProfileWithScheduler(singleProfile->name, singleProfile->reportingInterval, INFINITE_TIMEOUT, false, true, false, DEFAULT_FIRST_REPORT_INT, NULL) == T2ERROR_SUCCESS)
        {
            T2Info("Successfully set profile : %s\n", singleProfile->name);
            ret = T2ERROR_SUCCESS;
        }
        else
        {
            T2Error("Unable to register profile : %s with Scheduler\n", singleProfile->name);
        }

        /* Note: We already released xconfProfileLock above, so no need to unlock again */
        pthread_mutex_lock(&xconfProfileLock);
    }
    else
    {
        T2Error("XConf profile already added, can't have more then 1 profile\n");
    }

    pthread_mutex_unlock(&xconfProfileLock);

    T2Debug("%s --out\n", __FUNCTION__);
    return ret;
}

void ProfileXConf_updateMarkerComponentMap()
{
    T2Debug("%s ++in\n", __FUNCTION__);
    if(!initialized)
    {
        T2Error("profile list is not initialized yet, ignoring\n");
        return ;
    }
    size_t emIndex = 0;
    EventMarker *eMarker = NULL;
    pthread_mutex_lock(&xconfProfileLock);
    if(singleProfile)
    {
        for(; emIndex < Vector_Size(singleProfile->eMarkerList); emIndex++)
        {
            eMarker = (EventMarker *)Vector_At(singleProfile->eMarkerList, emIndex);
            addT2EventMarker(eMarker->markerName, eMarker->compName, singleProfile->name, eMarker->skipFreq);
        }
    }
    else
    {
        T2Error("Profile not found in %s\n", __FUNCTION__);
    }
    pthread_mutex_unlock(&xconfProfileLock);
    T2Debug("%s --out\n", __FUNCTION__);
}

bool ProfileXConf_isNameEqual(char* profileName)
{
    bool isName = false;
    pthread_mutex_lock(&xconfProfileLock);
    if(initialized)
    {
        if(singleProfile && (singleProfile->name != NULL) && (profileName != NULL) && !strcmp(singleProfile->name, profileName)) //Adding NULL check to avoid strcmp crash
        {
            isName = true;
            T2Debug("singleProfile->name = %s and profileName = %s and return %s\n", singleProfile->name, profileName, isName ? "true" : "false");

        }
    }
    pthread_mutex_unlock(&xconfProfileLock);
    return isName;
}

T2ERROR ProfileXConf_delete(ProfileXConf *profile)
{
    T2Debug("%s ++in\n", __FUNCTION__);
    if(!initialized)
    {
        T2Error("profile list is not initialized yet, ignoring\n");
        return T2ERROR_FAILURE;
    }
    T2Debug("calling ProfileXConf_isNameEqual function form %s and line %d\n", __FUNCTION__, __LINE__);
    bool isNameEqual = ProfileXConf_isNameEqual(profile->name);

    pthread_mutex_lock(&xconfProfileLock);
    if(!singleProfile)
    {
        T2Error("Profile not found in %s\n", __FUNCTION__);
        pthread_mutex_unlock(&xconfProfileLock);
        return T2ERROR_FAILURE;
    }

    /* Copy profile name before unlocking to prevent use-after-free if
     * another thread deletes/frees singleProfile after we release xconfProfileLock.
     */
    char profileNameCopy[256] = {0};
    if(!isNameEqual && singleProfile && singleProfile->name)
    {
        strncpy(profileNameCopy, singleProfile->name, sizeof(profileNameCopy) - 1);
    }
    pthread_mutex_unlock(&xconfProfileLock);

    if(isNameEqual)
    {
        T2Info("Profile exists already, updating the config in file system\n");
        if(profile->cachedReportList != NULL)
        {
            singleProfile->isUpdated = true;
        }
    }
    else
    {
        /* Use copied profile name instead of singleProfile->name to avoid
         * use-after-free since we no longer hold xconfProfileLock.
         */
        if(profileNameCopy[0] != '\0')
        {
            if(T2ERROR_SUCCESS != unregisterProfileFromScheduler(profileNameCopy))
            {
                T2Error("Profile : %s failed to  unregister from scheduler\n", profileNameCopy);
            }
        }
    }

    /* CRITICAL: Actually wait for report to complete before deletion.
     * Without this wait, the profile could be deleted while CollectAndReportXconf is still running and accessing profile members,
     * causing use-after-free crash when CollectAndReportXconf() was still
     * accessing profile members during brief mutex holds (event encoding, etc).
     */
    pthread_mutex_lock(&xconfProfileLock);
    unsigned int waitIterations = 0;
    const unsigned int LOG_INTERVAL = 3000;  // Log every 3000 iterations (30 seconds at 10ms per iteration)
    while(singleProfile && singleProfile->reportInProgress)
    {
        if(waitIterations % LOG_INTERVAL == 0)
        {
            T2Info("Waiting for CollectAndReportXconf to be complete : %s\n", singleProfile->name);
        }
        waitIterations++;
        pthread_mutex_unlock(&xconfProfileLock);
        usleep(10000);  // 10ms polling interval
        pthread_mutex_lock(&xconfProfileLock);
    }

    profile->reportThread = singleProfile->reportThread;

    size_t count = Vector_Size(singleProfile->cachedReportList);
    // Copy any cached message present in previous single profile to new profile
    if(isNameEqual)
    {
        profile->bClearSeekMap = singleProfile->bClearSeekMap ;
        /* reportInProgress is protected by xconfProfileLock (already held) */
        profile->reportInProgress = false;
        if(count > 0 && profile->cachedReportList != NULL)
        {
            T2Info("There are %zu cached reports in the profile \n", count);
            size_t index = 0;
            while(index < count)
            {
                Vector_PushBack(profile->cachedReportList, (void *) Vector_At(singleProfile->cachedReportList, 0));
                Vector_RemoveItem(singleProfile->cachedReportList, (void *) Vector_At(singleProfile->cachedReportList, 0), NULL);/*TODO why this instead of Vector_destroy*/
                index++;
            }
        }
    }
    else
    {
        if(count > 0)  //Destroy the cachedReportList vector when the profile name is not equal
        {
            Vector_Destroy(singleProfile->cachedReportList, free);
            singleProfile->cachedReportList = NULL;
        }
    }
    // copy max events irrespective of the profile name
    // Copy the event's recived till now and pass it on to the new profile
    if((Vector_Size(singleProfile->eMarkerList) > 0) && (Vector_Size(profile->eMarkerList) > 0))
    {
        size_t i, j;
        T2Info("check the events from the old profile and forward to the new profile \n");
        for (j = 0; j < Vector_Size(profile->eMarkerList); j++)
        {
            EventMarker *eMarkerNew = NULL;
            eMarkerNew = (EventMarker *)Vector_At(profile->eMarkerList, j);
            T2Debug("Check the New Event : %s index : %zu \n", eMarkerNew->markerName, j);
            for (i = 0; i < Vector_Size(singleProfile->eMarkerList); i++)
            {
                EventMarker *eMarkerCurrent = NULL;
                eMarkerCurrent = (EventMarker *)Vector_At(singleProfile->eMarkerList, i);
                T2Debug("Check the Old Event : %s index : %zu \n", eMarkerCurrent->markerName, i);
                if((strcmp(eMarkerNew->markerName, eMarkerCurrent->markerName) == 0) && eMarkerNew->mType == eMarkerCurrent->mType)
                {
                    T2Debug("Event marker with name : %s type %d is in both profiles copy the value \n", eMarkerCurrent->markerName, eMarkerCurrent->mType);
                    switch(eMarkerNew->mType)
                    {
                    case MTYPE_XCONF_COUNTER:
                        T2Debug("Marker type MTYPE_XCONF_COUNTER and value : %d \n", eMarkerCurrent->u.count);
                        eMarkerNew->u.count = eMarkerCurrent->u.count;
                        break;
                    case MTYPE_XCONF_ABSOLUTE:
                        T2Debug("Marker type MTYPE_XCONF_ABSOLUTE and value : %s \n", eMarkerCurrent->u.markerValue);
                        if (eMarkerCurrent->u.markerValue != NULL)
                        {
                            eMarkerNew->u.markerValue = strdup(eMarkerCurrent->u.markerValue);
                        }
                        break;
                    case MTYPE_XCONF_ACCUMULATE:
                        count =  Vector_Size(eMarkerCurrent->u.accumulatedValues);
                        T2Debug("Marker type MTYPE_XCONF_ACCUMULATE and count : %zu \n", count);
                        if(eMarkerCurrent->u.accumulatedValues != NULL && count > 0)
                        {
                            size_t index = 0;
                            while(index < count)
                            {
                                Vector_PushBack(eMarkerNew->u.accumulatedValues, (void *) Vector_At(eMarkerCurrent->u.accumulatedValues, 0));
                                Vector_RemoveItem(eMarkerCurrent->u.accumulatedValues, (void *) Vector_At(eMarkerCurrent->u.accumulatedValues, 0), NULL);
                                index++;
                            }
                        }
                        break;
                    case MTYPE_XCONF_SSV:
                        T2Debug("Marker type MTYPE_XCONF_SSV and value : %s \n", eMarkerCurrent->u.ssvValues ? eMarkerCurrent->u.ssvValues : "NULL");
                        if (eMarkerCurrent->u.ssvValues != NULL)
                        {
                            eMarkerNew->u.ssvValues = strdup(eMarkerCurrent->u.ssvValues);
                        }
                        if (eMarkerCurrent->ssvValuesTimestamp != NULL)
                        {
                            eMarkerNew->ssvValuesTimestamp = strdup(eMarkerCurrent->ssvValuesTimestamp);
                        }
                        break;
                    default:
                        T2Error("The Marker Type with enum %d is not supported \n", eMarkerNew->mType);
                        break;
                    }
                    Vector_RemoveItem(singleProfile->eMarkerList, (void *) eMarkerCurrent, freeEMarker);
                    break;
                }
            }
        }
    }


    if (Vector_Size(singleProfile->gMarkerList) > 0 )
    {
        if(isNameEqual)
        {
            freeGrepSeekProfile(profile->grepSeekProfile);
            profile->grepSeekProfile = singleProfile->grepSeekProfile;
            profile->grepSeekProfile->execCounter = 0;
            singleProfile->grepSeekProfile = NULL;
        }
#ifdef PERSIST_LOG_MON_REF
        else
        {
            removeProfileFromDisk(SEEKFOLDER, singleProfile->name);
        }
#endif
    }


    T2Info("removing profile : %s\n", singleProfile->name);
    freeProfileXConf();

    pthread_mutex_unlock(&xconfProfileLock);
    T2Debug("%s --out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

bool ProfileXConf_isSet()
{
    bool isSet = false;
    pthread_mutex_lock(&xconfProfileLock);

    if(singleProfile != NULL)
    {
        T2Debug("ProfileXConf is set\n");
        isSet = true;
    }

    pthread_mutex_unlock(&xconfProfileLock);
    return isSet;
}

char* ProfileXconf_getName()
{
    char* profileName = NULL ;
    pthread_mutex_lock(&xconfProfileLock);
    if(initialized)
    {
        if(singleProfile)
        {
            profileName = strdup(singleProfile->name);
        }
    }
    pthread_mutex_unlock(&xconfProfileLock);
    return profileName;
}

void ProfileXConf_notifyTimeout(bool isClearSeekMap, bool isOnDemand)
{
    T2Debug("%s ++in\n", __FUNCTION__);

    int reportThreadStatus = 0 ;
    pthread_mutex_lock(&xconfProfileLock);
    if(!singleProfile)
    {
        T2Error("Profile not found in %s\n", __FUNCTION__);
        pthread_mutex_unlock(&xconfProfileLock);
        return ;
    }
    isOnDemandReport = isOnDemand;
    /* reportInProgress is protected by xconfProfileLock (already held) */
    if(!singleProfile->reportInProgress)
    {
        singleProfile->bClearSeekMap = isClearSeekMap;
        singleProfile->reportInProgress = true;

        if (reportThreadExits)
        {
            pthread_cond_signal(&reuseThread);
        }
        else
        {
            reportThreadStatus = pthread_create(&singleProfile->reportThread, NULL, CollectAndReportXconf, NULL);
            if ( reportThreadStatus != 0 )
            {
                T2Error("Failed to create report thread with error code = %d !!! \n", reportThreadStatus);
            }
            else
            {
                /* Set flag immediately so ProfileXConf_uninit can find and
                 * join this thread.  Without this, there is a race window
                 * between pthread_create returning and the new thread
                 * setting reportThreadExits=true inside CollectAndReportXconf,
                 * during which uninit would skip the join and free resources
                 * the thread is about to use. */
                reportThreadExits = true;
            }
        }
    }
    else
    {
        T2Warning("Received profileTimeoutCb while previous callback is still in progress - ignoring the request\n");
    }

    pthread_mutex_unlock(&xconfProfileLock);

    T2Debug("%s --out\n", __FUNCTION__);
}


T2ERROR ProfileXConf_storeMarkerEvent(T2Event *eventInfo)
{
    T2Debug("%s ++in\n", __FUNCTION__);

    pthread_mutex_lock(&xconfProfileLock);
    if(!singleProfile)
    {
        T2Error("Profile not found in %s\n", __FUNCTION__);
        pthread_mutex_unlock(&xconfProfileLock);
        return T2ERROR_FAILURE;
    }

    size_t eventIndex = 0;
    EventMarker *lookupEvent = NULL;
    for(; eventIndex < Vector_Size(singleProfile->eMarkerList); eventIndex++)
    {
        EventMarker *tempEventMarker = (EventMarker *)Vector_At(singleProfile->eMarkerList, eventIndex);
        if(!strcmp(tempEventMarker->markerName, eventInfo->name))
        {
            lookupEvent = tempEventMarker;
            break;
        }
    }
    int arraySize = 0;
    if(lookupEvent != NULL)
    {
        switch(lookupEvent->mType)
        {
        case MTYPE_XCONF_COUNTER:
            lookupEvent->u.count++;
            T2Debug("Increment marker count to : %d\n", lookupEvent->u.count);
            break;

        case MTYPE_XCONF_ACCUMULATE:
        {
            const char *safeValue = (eventInfo->value != NULL) ? eventInfo->value : "";
            T2Debug("Marker type is ACCUMULATE Event Value : %s\n", safeValue);
            if(!lookupEvent->reportEmptyParam && isEmptySubscriberValue(safeValue))
            {
                T2Debug("Skipping empty/null subscribe marker value for %s\n", lookupEvent->markerName);
                break;
            }
            arraySize = Vector_Size(lookupEvent->u.accumulatedValues);
            T2Debug("Current array size : %d \n", arraySize);
            if( arraySize < MAX_ACCUMULATE)
            {
                Vector_PushBack(lookupEvent->u.accumulatedValues, strdup(safeValue));
                T2Debug("Sucessfully added value into vector New Size : %d\n", ++arraySize);
            }
            else if ( arraySize == MAX_ACCUMULATE )
            {
                T2Warning("Max size of the array has been reached appending warning message : %s\n", MAX_ACCUMULATE_MSG);
                Vector_PushBack(lookupEvent->u.accumulatedValues, strdup(MAX_ACCUMULATE_MSG));
                T2Debug("Sucessfully added warning message into vector New Size : %d\n", ++arraySize);
            }
            else
            {
                T2Warning("Max size of the array has been reached Ignore New Value\n");
            }
            break;
        }

        case MTYPE_XCONF_SSV:
        {
            const char *safeValue = (eventInfo->value != NULL) ? eventInfo->value : "";
            T2Debug("Marker type is SSV Event Value : %s\n", safeValue);
            if(!lookupEvent->reportEmptyParam && (safeValue[0] == '\0' || safeValue[0] == ' ' || strncmp(safeValue, "NULL", 4) == 0))
            {
                T2Debug("Skipping empty/null subscribe marker value for %s\n", lookupEvent->markerName);
                break;
            }
            size_t ssvCount = countSSVValues(lookupEvent->u.ssvValues);
            T2Debug("Current SSV string size: %zu\n", ssvCount);

            if(ssvCount < MAX_SSV)
            {
                char *newValue = NULL;
                if(ssvCount == 0)
                {
                    newValue = strdup(safeValue);
                    if(newValue == NULL)
                    {
                        T2Error("Failed to allocate memory for ssvValues\n");
                        break;
                    }
                    if(lookupEvent->u.ssvValues != NULL)
                    {
                        free(lookupEvent->u.ssvValues);
                    }
                }
                else
                {
                    size_t existingLen = strlen(lookupEvent->u.ssvValues);
                    size_t valueLen = strlen(safeValue);
                    if(existingLen > (size_t)-1 - valueLen - 2)
                    {
                        T2Error("SSV string size overflow for %s\n", lookupEvent->markerName);
                        break;
                    }
                    size_t newSize = existingLen + valueLen + 2;
                    newValue = (char *)malloc(newSize);
                    if(newValue == NULL)
                    {
                        T2Error("Failed to allocate memory for ssvValues update\n");
                        break;
                    }
                    snprintf(newValue, newSize, "%s;%s", lookupEvent->u.ssvValues, safeValue);
                    free(lookupEvent->u.ssvValues);
                }
                lookupEvent->u.ssvValues = newValue;
                size_t newCount = countSSVValues(lookupEvent->u.ssvValues);
                T2Debug("Successfully added value to SSV string. New size: %zu\n", newCount);

                if(newCount == MAX_SSV)
                {
                    T2Warning("Max size of the SSV string has been reached. Ignore new value if any.\n");
                }
            }
            else
            {
                T2Warning("Max size of the SSV string has been reached. Ignore new value if any.\n");
            }
            break;
        }

        case MTYPE_XCONF_ABSOLUTE:
        default:
        {
            const char *safeValue = (eventInfo->value != NULL) ? eventInfo->value : "";
            if(!lookupEvent->reportEmptyParam && isEmptySubscriberValue(safeValue))
            {
                T2Debug("Skipping empty/null subscribe marker value for %s\n", lookupEvent->markerName);
                break;
            }
            if(lookupEvent->u.markerValue)
            {
                free(lookupEvent->u.markerValue);
            }
            lookupEvent->u.markerValue = strdup(safeValue);
            T2Debug("New marker value saved : %s\n", lookupEvent->u.markerValue);
            break;
        }
        }
    }
    else
    {
        T2Error("Event name : %s value : %s\n", eventInfo->name, eventInfo->value);
        T2Error("Event doens't match any marker information, shouldn't come here\n");
        pthread_mutex_unlock(&xconfProfileLock);
        return T2ERROR_FAILURE;
    }

    pthread_mutex_unlock(&xconfProfileLock);

    T2Debug("%s --out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}
#ifdef GTEST_ENABLE
void test_setReportUploadStatusState(bool isOnDemand, bool isAbort)
{
    pthread_mutex_lock(&xconfProfileLock);
    isOnDemandReport = isOnDemand;
    isAbortTriggered = isAbort;
    pthread_mutex_unlock(&xconfProfileLock);
}

void test_publishReportUploadStatusForResult(T2ERROR ret)
{
    publishReportUploadStatusForResult(ret);
}

void test_set_reportThreadExits(bool value)
{
    reportThreadExits = value;
}
#endif
