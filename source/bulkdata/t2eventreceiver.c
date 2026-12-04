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

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>

#include "t2eventreceiver.h"

#include "t2common.h"
#include "t2collection.h"
#include "t2markers.h"
#include "telemetry2_0.h"
#include "profile.h"
#include "t2log_wrapper.h"
#include "busInterface.h"
#include "dca.h"

#define T2EVENTQUEUE_MAX_LIMIT 200
#define MESSAGE_DELIMITER "<#=#>"
#define MAX_EVENT_NAME_LEN 256
#define MAX_EVENT_VALUE_LEN 4096
#define MAX_CACHE_LINE_LEN (MAX_EVENT_NAME_LEN + sizeof(MESSAGE_DELIMITER) - 1 + MAX_EVENT_VALUE_LEN)

static queue_t *eQueue = NULL;
static bool EREnabled = false;
static bool stopDispatchThread = true;

static pthread_t erThread;
static pthread_mutex_t erMutex;
static pthread_cond_t erCond;
static pthread_mutex_t sTDMutex;

T2ERROR ReportProfiles_storeMarkerEvent(char *profileName, T2Event *eventInfo);

/**
* @brief Function like strstr but based on the string delimiter.
*
* @param[in] str    String.
* @param[in] delim  Delimiter.
*
* @return Returns the output string.
*/
static char *strSplit(char *str, char *delim)
{
    static char *next_str;
    char *last = NULL;
    if(str != NULL)
    {
        next_str = str;
    }

    if(NULL == next_str)
    {
        return next_str;
    }

    last = strstr(next_str, delim);
    if(NULL == last)
    {
        char *ret = next_str;
        next_str = NULL;
        return ret;
    }

    char *ret = next_str;
    *last = '\0';
    next_str = last + strlen(delim);
    return ret;
}

static bool isValidEventLength(const char *name, const char *value)
{
    if(name == NULL || value == NULL)
    {
        return false;
    }

    size_t nameLen = strlen(name);
    size_t valueLen = strlen(value);
    if(nameLen == 0 || nameLen > MAX_EVENT_NAME_LEN || valueLen > MAX_EVENT_VALUE_LEN)
    {
        T2Warning("Dropping oversized telemetry event: nameLen=%zu valueLen=%zu\n", nameLen, valueLen);
        return false;
    }

    return true;
}

void freeT2Event(void *data)
{
    if(data != NULL)
    {
        T2Event *event = (T2Event *)data;
        free(event->name);
        free(event->value);
        free(event);
    }
}

void T2ER_PushDataWithDelim(char* eventInfo, char* user_data)
{
    (void) user_data; //To fic compiler warning.
    T2Debug("%s ++in\n", __FUNCTION__);
    int ret = 0;

    if(EREnabled)
    {
        if(!eventInfo)
        {
            T2Error("EventInfo is NULL, ignoring the notification\n");
        }
        else
        {
            if(pthread_mutex_lock(&erMutex) != 0) // mutex lock failed, without lock the data shouldn't be accessed
            {
                T2Error("%s pthread_mutex_lock for erMutex failed\n", __FUNCTION__);
                return;
            }
            T2Debug("Received eventInfo : %s\n", eventInfo);
            char* token = strSplit(eventInfo, MESSAGE_DELIMITER);
            if(token != NULL)
            {
                char* valueToken = strSplit(NULL, MESSAGE_DELIMITER);
                if(valueToken != NULL)
                {
                    if(!isValidEventLength(token, valueToken))
                    {
                        T2Warning("Dropping event with invalid length for eventName : %s eventValue : %s\n", token, valueToken);
                    }
                    else if(t2_queue_count(eQueue) > T2EVENTQUEUE_MAX_LIMIT)
                    {
                        T2Warning("T2EventQueue max limit : %d reached, dropping packet for eventName : %s eventValue : %s\n",
                                  T2EVENTQUEUE_MAX_LIMIT, token, valueToken);
                    }
                    else
                    {
                        T2Event *event = (T2Event *) malloc(sizeof(T2Event));
                        if(event != NULL)
                        {
                            event->name = strdup(token);
                            event->value = strdup(valueToken);
                            if(event->name != NULL && event->value != NULL)
                            {
                                T2Debug("Adding eventName : %s eventValue : %s to t2event queue\n", event->name, event->value);
                                t2_queue_push(eQueue, (void *) event);
                                // Check stopDispatchThread with proper lock to avoid stale reads from compiler
                                // optimizations or CPU caching. We hold sTDMutex while reading stopDispatchThread
                                // to ensure proper synchronization with the thread that sets this flag.
                                if(pthread_mutex_lock(&sTDMutex) == 0)
                                {
                                    bool shouldSignal = !stopDispatchThread;
                                    pthread_mutex_unlock(&sTDMutex);
                                    if(shouldSignal)
                                    {
                                        ret = pthread_cond_signal(&erCond);
                                        if(ret != 0) // pthread cond signal failed so return after unlocking the mutex
                                        {
                                            T2Error("%s pthread_cond_signal for erCond failed with error code : %d\n", __FUNCTION__, ret);
                                        }
                                    }
                                }
                            }
                            else
                            {
                                free(event->name);
                                free(event->value);
                                free(event);
                                T2Error("Failed to duplicate event memory\n");
                            }
                        }
                    }
                }
                else
                {
                    T2Error("Missing event value\n");
                }
            }
            else
            {
                T2Error("Missing delimiter in the event received\n");
            }
            if(pthread_mutex_unlock(&erMutex) != 0) // mutex unlock failed
            {
                T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
                return;
            }
        }
    }
    else
    {
        T2Warning("ER is not initialized, ignoring telemetry events for now\n");
    }
    T2Debug("%s --out\n", __FUNCTION__);
}

void T2ER_Push(char* eventName, char* eventValue)
{
    T2Debug("%s ++in\n", __FUNCTION__);
    int ret = 0;

    if(EREnabled)
    {
        if(!eventName || !eventValue)
        {
            T2Error("EventName or EventValue is NULL, ignoring the notification\n");
        }
        else
        {
            if(pthread_mutex_lock(&erMutex) != 0) //mutex lock failed, without lock eQueue shouldn't be accessed
            {
                T2Error("%s pthread_mutex_lock for erMutex failed\n", __FUNCTION__);
                return;
            }
            if(!isValidEventLength(eventName, eventValue))
            {
                T2Warning("Dropping event with invalid length for eventName : %s eventValue : %s\n", eventName, eventValue);
            }
            else if(t2_queue_count(eQueue) > T2EVENTQUEUE_MAX_LIMIT)
            {
                T2Warning("T2EventQueue max limit : %d reached, dropping packet for eventName : %s eventValue : %s\n",
                          T2EVENTQUEUE_MAX_LIMIT, eventName, eventValue);
            }
            else
            {
                T2Debug("Received eventInfo : %s value : %s\n", eventName, (char* ) eventValue);
                T2Event *event = (T2Event *) malloc(sizeof(T2Event));
                if(event != NULL)
                {
                    event->name = strdup(eventName);
                    event->value = strdup(eventValue);
                    if(event->name != NULL && event->value != NULL)
                    {
                        T2Debug("Adding eventName : %s eventValue : %s to t2event queue\n", event->name, event->value);
                        t2_queue_push(eQueue, (void *) event);
                    }
                    else
                    {
                        free(event->name);
                        free(event->value);
                        free(event);
                        T2Error("Failed to duplicate event memory\n");
                    }
                }

            }
            // Unlock erMutex before acquiring sTDMutex to avoid lock order reversal and potential deadlock
            if(pthread_mutex_unlock(&erMutex) != 0)
            {
                T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
            }
            // Signal dispatch thread if needed (after releasing erMutex)
            bool shouldSignal = false;
            if(pthread_mutex_lock(&sTDMutex) == 0)
            {
                shouldSignal = !stopDispatchThread;
                pthread_mutex_unlock(&sTDMutex);
            }
            if(shouldSignal)
            {
                ret = pthread_cond_signal(&erCond);
                if(ret != 0)
                {
                    T2Error("%s pthread_cond_signal for erCond failed with error code : %d\n", __FUNCTION__, ret);
                }
            }
            free(eventName);
            free(eventValue);
        }
    }
    else
    {
        T2Warning("ER is not initialized, ignoring telemetry events for now\n");
    }
    T2Debug("%s --out\n", __FUNCTION__);
}

void* T2ER_EventDispatchThread(void *arg)
{
    (void) arg; // To avoid compiler warning
    T2Debug("%s ++in\n", __FUNCTION__);
    Vector *profileList = NULL;
    bool shouldContinue = true;
    while(shouldContinue)
    {
        if(pthread_mutex_lock(&erMutex) != 0) // mutex lock failed, without locking eQueue shouldn't be accessed
        {
            T2Error("%s pthread_mutex_lock for erMutex failed\n", __FUNCTION__);
            return NULL;
        }
        T2Debug("Checking for events in event queue , event count = %d\n", t2_queue_count(eQueue));
        while(t2_queue_count(eQueue) == 0 && shouldContinue)
        {
            T2Debug("Event Queue size is 0, Waiting events from T2ER_Push\n");
            int ret = pthread_cond_wait(&erCond, &erMutex);
            if(ret != 0) // pthread cond wait failed return after unlock
            {
                T2Error("%s pthread_cond_wait failed with error code: %d\n", __FUNCTION__, ret);
                if(pthread_mutex_unlock(&erMutex) != 0)
                {
                    T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
                }
                return NULL;
            }
            T2Debug("Received signal from T2ER_Push\n");
            // Release erMutex before acquiring sTDMutex to avoid lock order reversal and potential deadlock
            if(pthread_mutex_unlock(&erMutex) != 0)
            {
                T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
                return NULL;
            }
            // Re-check shouldContinue after waking up from condition wait
            if(pthread_mutex_lock(&sTDMutex) == 0)
            {
                shouldContinue = !stopDispatchThread;
                pthread_mutex_unlock(&sTDMutex);
            }
            else
            {
                shouldContinue = false; // Exit on lock failure
            }
            // Re-acquire erMutex before checking queue count again
            if(pthread_mutex_lock(&erMutex) != 0)
            {
                T2Error("%s pthread_mutex_lock for erMutex failed\n", __FUNCTION__);
                return NULL;
            }
        }

        if(t2_queue_count(eQueue) > 0 && shouldContinue)
        {
            T2Event *event = (T2Event *)t2_queue_pop(eQueue);
            if(event == NULL)
            {
                T2Error("event data in queue points to NULL\n");
                if(pthread_mutex_unlock(&erMutex) != 0) //unlock failed continue to next event data
                {
                    T2Error("pthread_mutex_unlock for erMutex failed\n");
                }
                continue;
            }
            if(pthread_mutex_unlock(&erMutex) != 0) // unlock failed so return from the EventDispatch thread
            {
                T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
                return NULL;
            }
            Vector_Create(&profileList);
            if(T2ERROR_SUCCESS == getMarkerProfileList(event->name, &profileList))
            {
                T2Debug("Found matching profileIDs for event with markerName : %s value : %s\n", event->name, event->value);
                size_t index = 0;
                for(; index < Vector_Size(profileList); index++)
                {
                    T2Debug("Storing in profile : %s\n", (char *)Vector_At(profileList, index));
                    ReportProfiles_storeMarkerEvent((char *)Vector_At(profileList, index), event);
                }
            }
            else
            {
                T2Debug("No Matching Profiles for event with MarkerName : %s Value : %s - Ignoring\n", event->name, event->value);
            }
            Vector_Destroy(profileList, free);
            freeT2Event(event);
        }
        else
        {
            if(pthread_mutex_unlock(&erMutex) != 0)
            {
                T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
                return NULL;
            }
        }
        // Check if thread should continue
        if(pthread_mutex_lock(&sTDMutex) == 0)
        {
            shouldContinue = !stopDispatchThread;
            pthread_mutex_unlock(&sTDMutex);
        }
        else
        {
            shouldContinue = false; // Exit on lock failure
        }
    }
    T2Debug("%s --out\n", __FUNCTION__);
    return NULL;
}

T2ERROR T2ER_Init()
{
    T2Debug("%s ++in\n", __FUNCTION__);
    if(EREnabled)
    {
        T2Debug("T2ER already initialized, ignoring\n");
        return T2ERROR_SUCCESS;
    }
    eQueue = t2_queue_create();
    if(eQueue == NULL)
    {
        T2Error("Failed to create Event Receiver Queue\n");
        return T2ERROR_FAILURE;
    }
    int pthread_ret = 0;
    pthread_ret = pthread_mutex_init(&sTDMutex, NULL);
    if(pthread_ret != 0)
    {
        T2Error("%s Mutex init for sTDMutex failed with error code: %d\n", __FUNCTION__, pthread_ret);
        return T2ERROR_FAILURE;
    }
    pthread_ret = pthread_mutex_init(&erMutex, NULL);
    if(pthread_ret != 0)
    {
        T2Error("%s Mutex init for erMutex failed with error code: %d\n", __FUNCTION__, pthread_ret);
        return T2ERROR_FAILURE;
    }
    pthread_ret = pthread_cond_init(&erCond, NULL);
    if(pthread_ret != 0)
    {
        T2Error("%s Mutex init for erMutex failed with error code: %d\n", __FUNCTION__, pthread_ret);
        return T2ERROR_FAILURE;
    }

    EREnabled = true;

    if(isRbusEnabled())
    {
        T2Debug("Register event call back function T2ER_Push \n");
        registerForTelemetryEvents(T2ER_Push);
    }
    else
    {
        T2Debug("Register event call back function T2ER_PushDataWithDelim \n");
        registerForTelemetryEvents(T2ER_PushDataWithDelim);
    }

    if (!createSecureTempFlag("/tmp/.t2ReadyToReceiveEvents"))
    {
        T2Error("Failed to create /tmp/.t2ReadyToReceiveEvents flag file\n");
    }
    setT2EventReceiveState(T2_STATE_COMPONENT_READY);
    T2Info("T2 is now Ready to Receive Events\n");

    T2Debug("%s --out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

T2ERROR T2ER_StartDispatchThread()
{
    T2Debug("%s ++in\n", __FUNCTION__);

    if(pthread_mutex_lock(&sTDMutex) != 0)
    {
        T2Error("%s pthread_mutex_lock for sTDMutex failed\n", __FUNCTION__);
        return T2ERROR_FAILURE;
    }
    if(!EREnabled || !stopDispatchThread)
    {
        T2Info("T2ER isn't initialized or dispatch thread is already running\n");
        if(pthread_mutex_unlock(&sTDMutex) != 0)
        {
            T2Error("%s pthread_mutex_unlock for sTDMutex failed\n", __FUNCTION__);
        }
        return T2ERROR_FAILURE;
    }
    stopDispatchThread = false;
    if(pthread_create(&erThread, NULL, T2ER_EventDispatchThread, NULL) != 0) // pthread_create failed so return after unlock as already stopDispatchThread is locked.
    {
        T2Error("%s T2ER_EventDispatchThread creation failed\n", __FUNCTION__);
    }

    if(pthread_mutex_unlock(&sTDMutex) != 0)
    {
        T2Error("%s pthread_mutex_unlock for sTDMutex failed\n", __FUNCTION__);
        return T2ERROR_FAILURE;
    }
    T2Debug("%s --out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

static T2ERROR flushCacheFromFile(void)
{
    T2Debug("%s ++in\n", __FUNCTION__);
    FILE *fp;
    char *telemetry_data = NULL;
    const size_t data_capacity = MAX_CACHE_LINE_LEN + 2; // room for '\n' and NUL
    size_t data_len;
    int read_error = 0;

    int cache_fd = openSecureFileNoFollow(T2_CACHE_FILE, O_RDONLY, 0);
    if(cache_fd >= 0)
    {
        fp = fdopen(cache_fd, "r");
        telemetry_data = fp ? (char *) malloc(data_capacity) : NULL;
        if(fp && telemetry_data)
        {
            while(fgets(telemetry_data, (int) data_capacity, fp) != NULL)
            {
                data_len = strlen(telemetry_data);
                if(data_len > 0 && telemetry_data[data_len - 1] == '\n' )
                {
                    telemetry_data[data_len - 1] = '\0' ;
                }
                else if(data_len == data_capacity - 1)
                {
                    int ch;
                    T2Warning("Dropping oversized cache record\n");
                    while((ch = fgetc(fp)) != '\n' && ch != EOF)
                    {
                        ;
                    }
                    continue;
                }

                T2Debug("T2: Sending cache event : %s\n", telemetry_data);
                T2ER_PushDataWithDelim(telemetry_data, NULL);
            }

            //If fgets() returned NULL. Confirm whether this was normal EOF or a read failure
            if(ferror(fp) || !feof(fp))
            {
                read_error = 1;
                T2Error("Failed to read cache file %s\n", T2_CACHE_FILE);
            }
            free(telemetry_data);
            telemetry_data = NULL;
            fclose(fp);
            //Remove the cache file only after successful reading
            if(!read_error)
            {
                if(remove(T2_CACHE_FILE) != 0)
                {
                    T2Error("Failed to remove the file %s\n", T2_CACHE_FILE);
                }
            }
        }
        else
        {
            free(telemetry_data);
            if(fp)
            {
                fclose(fp);
            }
            else
            {
                close(cache_fd);
            }
            T2Debug("fdopen or buffer allocation failed for %s\n", T2_CACHE_FILE);
        }
    }
    else
    {
        T2Debug("openSecureFileNoFollow failed for %s\n", T2_CACHE_FILE);
    }

    T2Debug("%s --out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

T2ERROR T2ER_StopDispatchThread()
{
    T2Debug("%s ++in\n", __FUNCTION__);
    int ret = 0;

    if(pthread_mutex_lock(&sTDMutex) != 0)
    {
        T2Error("%s pthread_mutex_lock for sTDMutex failed\n", __FUNCTION__);
        return T2ERROR_FAILURE;
    }
    if(!EREnabled || stopDispatchThread)
    {
        T2Info("T2ER isn't initialized or dispatch thread isn't running\n");
        if(pthread_mutex_unlock(&sTDMutex) != 0) // unlock failed so return from stopDispatchThread
        {
            T2Error("%s pthread_mutex_unlock for sTDMutex failed\n", __FUNCTION__);
        }
        return T2ERROR_FAILURE;
    }
    stopDispatchThread = true;

    // Release sTDMutex before acquiring erMutex to avoid lock order reversal and potential deadlock
    if(pthread_mutex_unlock(&sTDMutex) != 0)
    {
        T2Error("%s pthread_mutex_unlock for sTDMutex failed\n", __FUNCTION__);
        return T2ERROR_FAILURE;
    }

    if(pthread_mutex_lock(&erMutex) != 0)
    {
        T2Error("%s pthread_mutex_lock for erMutex failed\n", __FUNCTION__);
        return T2ERROR_FAILURE;
    }
    ret = pthread_cond_signal(&erCond);
    if(ret != 0) //pthread_cond_signal failed so return after unlock
    {
        T2Error("%s pthread_cond_signal failed with error code %d\n", __FUNCTION__, ret);
        if(pthread_mutex_unlock(&erMutex) != 0)
        {
            T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
        }
        return T2ERROR_FAILURE;

    }
    if(pthread_mutex_unlock(&erMutex) != 0)
    {
        T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
        return T2ERROR_FAILURE;
    }

    // Re-acquire sTDMutex to safely access erThread
    if(pthread_mutex_lock(&sTDMutex) != 0)
    {
        T2Error("%s pthread_mutex_lock for sTDMutex failed\n", __FUNCTION__);
        return T2ERROR_FAILURE;
    }
    ret = pthread_detach(erThread);
    pthread_mutex_unlock(&sTDMutex);

    flushCacheFromFile();
    T2Debug("%s --out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

void T2ER_Uninit()
{
    T2Debug("%s ++in\n", __FUNCTION__);
    if(!EREnabled)
    {
        T2Debug("T2ER isn't initialized, ignoring\n");
        return;
    }
    EREnabled = false;

    pthread_t threadToJoin;
    if(pthread_mutex_lock(&sTDMutex) != 0) // mutex lock failed so return from T2ER_Uninit
    {
        T2Error("%s pthread_mutex_lock for sTDMutex failed\n", __FUNCTION__);
        return;
    }
    if(!stopDispatchThread)
    {
        stopDispatchThread = true;
        threadToJoin = erThread; // Save thread handle while holding lock
        if(pthread_mutex_unlock(&sTDMutex) != 0) //mutex unlock failed so return from T2ER_Uninit
        {
            T2Error("%s pthread_mutex_unlock for sTDMutex failed\n", __FUNCTION__);
            return;
        }

        if(pthread_mutex_lock(&erMutex) != 0) //mutex lock failed so return from T2ER_Uninit
        {
            T2Error("%s pthread_mutex_lock for erMutex failed\n", __FUNCTION__);
            return;
        }
        int ret = pthread_cond_signal(&erCond);
        if(ret != 0)
        {
            T2Error("%s pthread_cond_signal for erCond failed with error code %d\n", __FUNCTION__, ret);
        }
        if(pthread_mutex_unlock(&erMutex) != 0)
        {
            T2Error("%s pthread_mutex_unlock for erMutex failed\n", __FUNCTION__);
            return;
        }

        if(pthread_join(threadToJoin, NULL) != 0)
        {
            T2Error("%s erThread join failed\n", __FUNCTION__);
        }

        if(pthread_mutex_destroy(&erMutex) != 0)
        {
            T2Error("%s pthread_mutex_destroy for erMutex failed\n", __FUNCTION__);
            return;
        }
        if(pthread_mutex_destroy(&sTDMutex) != 0)
        {
            T2Error("%s pthread_mutex_destroy for sTDMutex failed\n", __FUNCTION__);
            return;
        }
        if(pthread_cond_destroy(&erCond) != 0)
        {
            T2Error("%s pthread_cond_destroy for erCond failed\n", __FUNCTION__);
            return;
        }
    }
    else
    {
        if(pthread_mutex_unlock(&sTDMutex) != 0)
        {
            T2Error("%s pthread_mutex_unlock for sTDMutex failed\n", __FUNCTION__);
            return;
        }
    }
    T2Debug("T2ER Event Dispatch Thread successfully terminated\n");
    t2_queue_destroy(eQueue, freeT2Event);
    eQueue = NULL;
    T2Debug("%s --out\n", __FUNCTION__);
}
