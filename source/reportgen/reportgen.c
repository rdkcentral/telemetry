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

#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <curl/curl.h>
#include <stdbool.h>

#include "reportgen.h"
#include "t2log_wrapper.h"
#include "telemetry2_0.h"
#include "t2common.h"
#include "dcautil.h"
#include "busInterface.h"
#ifdef SUPPORT_TYPING_FIELDS
#include <strings.h>
#endif

static bool checkForEmptyString( char* valueString )
{
    bool isEmpty = false ;
    T2Debug("%s ++in \n", __FUNCTION__);

    if(valueString)
    {
        // rbusInterface implementation explicitly adds string as "NULL" for parameters which doesn't exist on device
        // Consider "NULL" string value as qualified for empty string
        if(strlen(valueString) < 1 || !strncmp(valueString, " ", 1) || !strncmp(valueString, "NULL", 4))
        {
            isEmpty = true ;
        }
    }
    else
    {
        isEmpty = true;
    }
    T2Debug("%s --Out with return status as %s \n", __FUNCTION__, (isEmpty ? "true" : "false"));
    return isEmpty;
}

// Unlike checkForEmptyString, a value with leading/trailing spaces but real content is not empty.
static bool isEmptyMarkerValue(const char *value)
{
    if(value == NULL || strncmp(value, "NULL", sizeof("NULL")) == 0)
    {
        return true;
    }
    while(*value != '\0' && isspace((unsigned char) * value))
    {
        value++;
    }
    return (*value == '\0');
}

void freeParamValueSt(tr181ValStruct_t **valStructs, int valSize)
{
    int i;
    if(valStructs == NULL)
    {
        return ;
    }
    if(valSize)
    {
        for( i = 0; i < valSize; i++ )
        {
            if(valStructs[i])
            {
                if(valStructs[i]->parameterName)
                {
                    free(valStructs[i]->parameterName);
                }
                if(valStructs[i]->parameterValue)
                {
                    free(valStructs[i]->parameterValue);
                }
                free(valStructs[i]);
                valStructs[i] = NULL ;
            }
        }
        free(valStructs);
        valStructs = NULL;
    }
}

void freeProfileValues(void *data)
{
    T2Debug("%s ++in\n", __FUNCTION__);
    if(data != NULL)
    {
        profileValues *profVal = (profileValues *) data;
        freeParamValueSt(profVal->paramValues, profVal->paramValueCount);
        free(profVal);
    }
    T2Debug("%s --Out\n", __FUNCTION__);
}

// convert vector to json array it is responsbility of
// caller function to free the vector
void convertVectorToJson(cJSON *output, Vector *input)
{
    if(!output)
    {
        output = cJSON_CreateArray();
        if(output == NULL)
        {
            T2Error("cJSON_CreateArray failed.\n");
            return;
        }
    }
    int i, vectorSize = (int) Vector_Size(input);
    for(i = 0; i < vectorSize; i++)
    {
        char* eventValue = Vector_At(input, i);
        cJSON_AddItemToArray(output, cJSON_CreateString(eventValue));
    }
}

T2ERROR destroyJSONReport(cJSON *jsonObj)
{
    if(jsonObj == NULL)
    {
        T2Error("jsonObj Argument is NULL\n");
        return T2ERROR_INVALID_ARGS;
    }
    cJSON_Delete(jsonObj);
    return T2ERROR_SUCCESS;
}

void trimLeadingAndTrailingws(char* string)
{
    T2Debug("%s ++in \n", __FUNCTION__);
    int i = 0, j = 0;

    for(i = 0; string[i] == ' ' || string[i] == '\t'; i++); // To find first non-space character in the string

    for(j = 0; string[i]; i++) //To remove the leading whitespaces
    {
        string[j++] = string[i];
    }
    string[j] = '\0';
    j = -1;

    for(i = 0; string[i] != '\0'; i++)
    {
        if(string[i] != ' ' && string[i] != '\t') // To remove the trailing whitespaces
        {
            j = i; // To get the last non-space character in the string
        }
    }

    string[j + 1] = '\0';

    T2Debug("%s --Out \n", __FUNCTION__);

}

#ifdef SUPPORT_TYPING_FIELDS
static cJSON* addTypedParamValueToObject(cJSON *object, const char *name, tr181ValStruct_t *paramValue)
{
    if(object == NULL || name == NULL || paramValue == NULL)
    {
        return NULL;
    }

    switch(paramValue->type)
    {
    case TR181_TYPE_BOOLEAN:
    {
        bool boolValue = false;
        if(paramValue->parameterValue &&
                (strcasecmp(paramValue->parameterValue, "true") == 0 ||
                 strcmp(paramValue->parameterValue, "1") == 0))
        {
            boolValue = true;
        }
        return cJSON_AddBoolToObject(object, name, boolValue);
    }

    case TR181_TYPE_INT:
    case TR181_TYPE_LONG:
        return cJSON_AddNumberToObject(object, name,
                                       (double)strtoll(paramValue->parameterValue ? paramValue->parameterValue : "0", NULL, 10));

    case TR181_TYPE_UNSIGNED:
    case TR181_TYPE_UNSIGNED_LONG:
        return cJSON_AddNumberToObject(object, name,
                                       (double)strtoull(paramValue->parameterValue ? paramValue->parameterValue : "0", NULL, 10));

    case TR181_TYPE_FLOAT:
    case TR181_TYPE_DOUBLE:
        return cJSON_AddNumberToObject(object, name,
                                       strtod(paramValue->parameterValue ? paramValue->parameterValue : "0", NULL));

    case TR181_TYPE_STRING:
    case TR181_TYPE_DATETIME:
    case TR181_TYPE_BASE64:
    default:
        return cJSON_AddStringToObject(object, name, paramValue->parameterValue ? paramValue->parameterValue : "");
    }
}
#endif

/**
 * @brief Apply regex pattern to a string value and update it in place
 * @param inputValue Pointer to the string value to process (will be modified)
 * @param regexPattern Regex pattern to apply
 * @return T2ERROR_SUCCESS on success, T2ERROR_FAILURE on error
 */
static T2ERROR applyRegexToValue(char** inputValue, const char* regexPattern)
{
    if (!inputValue || !*inputValue || !regexPattern)
    {
        T2Error("Invalid arguments for regex operation\n");
        return T2ERROR_INVALID_ARGS;
    }

    regex_t regpattern;
    int rc = 0;
    size_t nmatch = 1;
    regmatch_t pmatch[2];
    char string[256] = {'\0'};

    rc = regcomp(&regpattern, regexPattern, REG_EXTENDED);
    if(rc != 0)
    {
        T2Warning("regcomp() failed, returning nonzero (%d)\n", rc);
        return T2ERROR_FAILURE;
    }
    else
    {
        T2Debug("regcomp() successful, returning value (%d)\n", rc);
        rc = regexec(&regpattern, *inputValue, nmatch, pmatch, 0);
        if(rc != 0)
        {
            T2Warning("regexec() failed, Failed to match '%s' with '%s',returning %d.\n",
                      *inputValue, regexPattern, rc);
            free(*inputValue);
            *inputValue = strdup("");
            if (*inputValue == NULL)
            {
                T2Error("strdup failed for empty string after regexec failure\n");
                regfree(&regpattern);
                return T2ERROR_FAILURE;
            }
        }
        else
        {
            T2Debug("regexec successful, Match is found %.*s\n",
                    pmatch[0].rm_eo - pmatch[0].rm_so, &(*inputValue)[pmatch[0].rm_so]);
            // Bounds check: ensure match length doesn't exceed buffer
            int matchLen = pmatch[0].rm_eo - pmatch[0].rm_so;
            if (matchLen >= (int)sizeof(string))
            {
                T2Warning("Regex match too long: %d bytes, truncating to %zu\n", matchLen, sizeof(string) - 1);
                matchLen = sizeof(string) - 1;
            }
            snprintf(string, sizeof(string), "%.*s", matchLen, &(*inputValue)[pmatch[0].rm_so]);
            free(*inputValue);
            *inputValue = strdup(string);
            if (*inputValue == NULL)
            {
                T2Error("strdup failed for matched string after regexec success\n");
                regfree(&regpattern);
                return T2ERROR_FAILURE;
            }
        }
        regfree(&regpattern);
    }

    return T2ERROR_SUCCESS;
}

cJSON* findOrCreateArrayItem(cJSON *array, int targetIndex)
{
    int currentSize = cJSON_GetArraySize(array);
    // Check if item already exists at any position
    for (int i = 0; i < currentSize; i++)
    {
        cJSON *item = cJSON_GetArrayItem(array, i);
        cJSON *indexObj = cJSON_GetObjectItem(item, "index");
        if (indexObj && atoi(indexObj->valuestring) == targetIndex)
        {
            return item;
        }
    }

    // If not found, create new item and add to array
    cJSON *newItem = cJSON_CreateObject();
    if(newItem == NULL)
    {
        T2Error("cJSON_CreateObject failed.. arrayItem is NULL \n");
        return NULL;
    }
    char indexStr[10];
    snprintf(indexStr, sizeof(indexStr), "%d", targetIndex);
    if(cJSON_AddStringToObject(newItem, "index", indexStr)  == NULL)
    {
        T2Error("cJSON_AddStringToObject failed.\n");
        cJSON_Delete(newItem);
        return NULL;
    }
    cJSON_AddItemToArray(array, newItem);
    return newItem;
}

#ifdef ENABLE_DYNAMIC_TABLE_SUPPORT
//Function to get the basePath like Device.WiFi.AccessPoint.
int getBasePath(const char *input, char *basePath, size_t maxLength)
{
    const char *p = input;

    // Find a digit with . before and after (table index)
    while (*p != '\0')
    {
        if (*(p + 1) != '\0' && *(p + 2) != '\0' && *p == '.' && isdigit((unsigned char) * (p + 1)) && *(p + 2) == '.')
        {
            size_t length = p - input + 1; // include the dot
            if (length < maxLength)
            {
                strncpy(basePath, input, length);
                basePath[length] = '\0';
                return 0;
            }
            else
            {
                return -1;
            }
        }
        p++;
    }

    // If not found, then the whole string - Fallback
    size_t length = strlen(input);

    // Check if the base path fits within the buffer
    if (length < maxLength)
    {
        strncpy(basePath, input, length);
        basePath[length] = '\0'; // Null-terminate the string
        return 0; // Success
    }
    else
    {
        // If truncation would occur, return failure
        return -1; // Failure
    }
}

/**
 * @brief Finds the best-matching DataModelTable entry based on a full parameter path.
 *
 * This function searches the given list of DataModelTables and returns the most specific
 * table whose reference string is a prefix of the provided full parameter string.
 * It ensures that the prefix match is on a valid boundary by checking the next character
 * (must be either end-of-string, '.', or a digit indicating table index).
 *
 * @param dataModelTableList Pointer to a vector containing DataModelTable entries.
 * @param fullParam          Full TR-181 style parameter path to search for.
 *
 * @return Pointer to the best-matching DataModelTable, or NULL if no match is found.
 *
 * Example:
 *   fullParam = "Device.WiFi.AccessPoint.1.AssociatedDevice.2.MACAddress"
 *   matching table->reference = "Device.WiFi.AccessPoint."
 */
DataModelTable *findTableByReference(Vector *dataModelTableList, const char *fullParam)
{
    DataModelTable *table = NULL;
    if (dataModelTableList != NULL && Vector_Size(dataModelTableList) > 0)
    {
        size_t bestMatchLength = 0;
        for (size_t tableCount = 0; tableCount < Vector_Size(dataModelTableList); tableCount++)
        {
            DataModelTable *tbl = (DataModelTable *)Vector_At(dataModelTableList, tableCount);
            if (!tbl || !tbl->reference)
            {
                continue;
            }
            if (strncmp(fullParam, tbl->reference, strlen(tbl->reference)) == 0)
            {
                char nextChar = fullParam[strlen(tbl->reference)];
                if (nextChar == '\0' || nextChar == '.' || isdigit(nextChar))
                {
                    if (strlen(tbl->reference) > bestMatchLength)
                    {
                        table = tbl;
                        bestMatchLength = strlen(tbl->reference);
                        T2Debug("Match found! table->reference = %s, fullParam = %s\n", table->reference, fullParam);
                    }
                }
            }
        }
    }
    return table;
}
#endif

bool isDataModelTable(const char *paramName)
{
    // Checking if the parameter name ends with a dot '.'
    size_t paramNameLength = strlen(paramName);
    return (paramNameLength > 0 && paramName[paramNameLength - 1] == '.');
}

T2ERROR encodeParamResultInJSON(cJSON *valArray, Vector *paramNameList, Vector *paramValueList, Vector *dataModelTableList)
{
#ifndef ENABLE_DYNAMIC_TABLE_SUPPORT
    (void)dataModelTableList;
#endif
    if(valArray == NULL || paramNameList == NULL || paramValueList == NULL)
    {
        T2Error("Invalid or NULL arguments\n");
        return T2ERROR_INVALID_ARGS;
    }
    size_t index = 0;
    T2Debug("%s ++in \n", __FUNCTION__);
    //printf("%ld %ld\n", Vector_Size(paramNameList), Vector_Size(paramValueList));

    for(; index < Vector_Size(paramNameList); index++)
    {
        Param* param = (Param *)Vector_At(paramNameList, index);
        //printf("Parameter Name : %s\n", param->name);
        tr181ValStruct_t **paramValues = ((profileValues *)Vector_At(paramValueList, index))->paramValues;
        if(param == NULL || paramValues == NULL )
        {
            // Ignore tr181 params returning null values in report
            continue ;
        }
        int paramValCount = ((profileValues *)Vector_At(paramValueList, index))->paramValueCount;
        T2Debug("Parameter Name : %s valueCount = %d\n", param->name, paramValCount);
        if(paramValCount == 0)
        {
            if(param->reportEmptyParam)
            {
                cJSON *arrayItem = cJSON_CreateObject();
                if(arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed.. arrayItem is NULL \n");
                    return T2ERROR_FAILURE;
                }
                T2Info("Parameter was not successfully retrieved... \n");
#ifdef SUPPORT_TYPING_FIELDS
                cJSON *nullItem = cJSON_CreateNull();
                if(nullItem == NULL)
                {
                    T2Error("cJSON_CreateNull failed.\n");
                    cJSON_Delete(arrayItem);
                    return T2ERROR_FAILURE;
                }
                cJSON_AddItemToObject(arrayItem, param->name, nullItem);
#else
                if(cJSON_AddStringToObject(arrayItem, param->name, "NULL")  == NULL)
                {
                    T2Error("cJSON_AddStringToObject failed.\n");
                    cJSON_Delete(arrayItem);
                    return T2ERROR_FAILURE;
                }
#endif
                cJSON_AddItemToArray(valArray, arrayItem);
            }
            else
            {
                continue ;
            }
        }
        else if(paramValCount == 1 && !isDataModelTable(param->name)) // Single value
        {
            if(paramValues[0])
            {
                if(param->reportEmptyParam || !checkForEmptyString(paramValues[0]->parameterValue))
                {
                    cJSON *arrayItem = cJSON_CreateObject();
                    if(arrayItem == NULL)
                    {
                        T2Error("cJSON_CreateObject failed.. arrayItem is NULL \n");
                        return T2ERROR_FAILURE;
                    }
                    if(param->trimParam)
                    {
                        trimLeadingAndTrailingws(paramValues[0]->parameterValue);
                    }
                    if(param->regexParam != NULL)
                    {
                        regex_t regpattern;
                        int rc = 0;
                        size_t nmatch = 1;
                        regmatch_t pmatch[2];
                        char string[256] = {'\0'};
                        rc = regcomp(&regpattern, param->regexParam, REG_EXTENDED);
                        if(rc != 0)
                        {
                            T2Warning("regcomp() failed, returning nonzero (%d)\n", rc);
                        }
                        else
                        {
                            T2Debug("regcomp() successful, returning value (%d)\n", rc);
                            rc = regexec(&regpattern, paramValues[0]->parameterValue, nmatch, pmatch, 0);
                            if(rc != 0)
                            {
                                T2Warning("regexec() failed, Failed to match '%s' with '%s',returning %d.\n", paramValues[0]->parameterValue, param->regexParam, rc);
                                free(paramValues[0]->parameterValue);
                                paramValues[0]->parameterValue = strdup("");
                            }
                            else
                            {
                                T2Debug("regexec successful, Match is found %.*s\n", pmatch[0].rm_eo - pmatch[0].rm_so, &paramValues[0]->parameterValue[pmatch[0].rm_so]);
                                sprintf(string, "%.*s", pmatch[0].rm_eo - pmatch[0].rm_so, &paramValues[0]->parameterValue[pmatch[0].rm_so]);
                                free(paramValues[0]->parameterValue);
                                paramValues[0]->parameterValue = strdup(string);
                            }
                            regfree(&regpattern);
                        }
                    }

#ifdef SUPPORT_TYPING_FIELDS
                    if(addTypedParamValueToObject(arrayItem, param->name, paramValues[0]) == NULL)
                    {
                        T2Error("addTypedParamValueToObject failed.\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
#else
                    if(cJSON_AddStringToObject(arrayItem, param->name, paramValues[0]->parameterValue)  == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed.\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
#endif
                    cJSON_AddItemToArray(valArray, arrayItem);
                }
            }
        }
        else
        {
#ifdef ENABLE_DYNAMIC_TABLE_SUPPORT
            if (((dataModelTableList != NULL) && (Vector_Size(dataModelTableList) > 0)))
            {
                int valIndex = 0;
                bool isTableEmpty = true;
                cJSON *arrayItem = NULL; // Initialize to NULL
                bool isNewPattern = true;
                cJSON *existingItem = NULL;

                char basePattern[512];
                int result = getBasePath(param->name, basePattern, sizeof(basePattern));
                if (result != 0)
                {
                    T2Error("basePattern is either truncated or invalid.");
                    return T2ERROR_FAILURE;
                }

                if (valArray == NULL || cJSON_GetArraySize(valArray) == 0)
                {
                    T2Error("ValArray is NULL\n");
                }
                else
                {
                    int arraySize = cJSON_GetArraySize(valArray);
                    for (int i = 0; i < arraySize; i++)
                    {
                        cJSON *existingObj = cJSON_GetArrayItem(valArray, i);
                        if (existingObj && cJSON_HasObjectItem(existingObj, basePattern))
                        {
                            existingItem = existingObj;
                            T2Debug("Found existing object for pattern: %s\n", basePattern);
                            isNewPattern = false;
                            break;
                        }
                    }
                }

                if (isNewPattern)
                {
                    T2Debug("Creating new object for pattern: %s\n", basePattern);
                    arrayItem = cJSON_CreateObject();
                    if (arrayItem == NULL)
                    {
                        T2Error("cJSON_CreateObject failed.. arrayItem is NULL \n");
                        return T2ERROR_FAILURE;
                    }
                }
                else
                {
                    arrayItem = existingItem;
                }

                DataModelTable *table = findTableByReference(dataModelTableList, param->name);
                if (table != NULL)
                {

                    for (; valIndex < paramValCount; valIndex++)
                    {
                        if (!checkForEmptyString(paramValues[valIndex]->parameterValue))
                        {
                            char *parameterName = strdup(paramValues[valIndex]->parameterName);
                            char *parameterWild = strdup(paramValues[valIndex]->parameterName);
                            size_t basePathLength = strlen(basePattern);
                            cJSON *currentObject = arrayItem;
                            char concatenatedKey[256] = "";
                            bool firstIndexHandled = false;
                            bool parameterConfigured = false;
                            char *token = strtok(parameterName + basePathLength, ".");


                            //Filtering the list based on DataModelParam List
                            for (size_t listCount = 0; listCount < Vector_Size(table->paramList); listCount++)
                            {
                                DataModelParam *list = (DataModelParam *)Vector_At(table->paramList, listCount);
                                if (parameterWild && matchesParameter(list->name, parameterWild))
                                {
                                    T2Debug("Match found!: list->name = %s, parameterWild = %s\n", list->name, parameterWild);
                                    parameterConfigured = true;
                                    break; // Parameter found, proceed with processing
                                }
                            }

                            // If parameter is not configured, skip processing this parameter
                            if (!parameterConfigured)
                            {
                                if (parameterName)
                                {
                                    free(parameterName);    // Free if allocated
                                }
                                if (parameterWild)
                                {
                                    free(parameterWild);    // Free if allocated
                                }
                                continue;
                            }


                            while (token != NULL)
                            {
                                char *nextToken = strtok(NULL, ".");
                                if (nextToken == NULL)
                                {
                                    // Adding final parameter
#ifdef SUPPORT_TYPING_FIELDS
                                    if (addTypedParamValueToObject(currentObject, token, paramValues[valIndex]) == NULL)
                                    {
                                        T2Error("addTypedParamValueToObject failed.\n");
#else
                                    if (cJSON_AddStringToObject(currentObject, token, paramValues[valIndex]->parameterValue) == NULL)
                                    {
                                        T2Error("cJSON_AddStringToObject failed.\n");
#endif
                                        if (parameterName)
                                        {
                                            free(parameterName);
                                        }
                                        if (parameterWild)
                                        {
                                            free(parameterWild);
                                        }
                                        cJSON_Delete(currentObject);
                                        return T2ERROR_FAILURE;
                                    }
                                }
                                else if (isdigit(token[0]))
                                {
                                    // Handle array item
                                    int index = atoi(token);
                                    if (!firstIndexHandled)
                                    {
                                        if (strlen(basePattern) >= sizeof(concatenatedKey))
                                        {
                                            T2Error("concatenatedKey buffer overflow: basePattern too long\n");
                                            if (parameterName)
                                            {
                                                free(parameterName);
                                            }
                                            if (parameterWild)
                                            {
                                                free(parameterWild);
                                            }
                                            return T2ERROR_FAILURE;
                                        }
                                        strcpy(concatenatedKey, basePattern);
                                    }
                                    // Create or get array
                                    cJSON *array = cJSON_GetObjectItem(currentObject, concatenatedKey);
                                    if (array == NULL)
                                    {
                                        array = cJSON_CreateArray();
                                        cJSON_AddItemToObject(currentObject, concatenatedKey, array);
                                    }
                                    // Find or create array item at correct position
                                    currentObject = findOrCreateArrayItem(array, index);
                                    concatenatedKey[0] = '\0';
                                    firstIndexHandled = true;
                                }
                                else
                                {
                                    // Build concatenated key with bounds checking
                                    if (concatenatedKey[0] != '\0')
                                    {
                                        size_t len = strlen(concatenatedKey);
                                        if (len + 1 >= sizeof(concatenatedKey))
                                        {
                                            T2Error("concatenatedKey buffer overflow: path too long\n");
                                            if (parameterName)
                                            {
                                                free(parameterName);
                                            }
                                            if (parameterWild)
                                            {
                                                free(parameterWild);
                                            }
                                            return T2ERROR_FAILURE;
                                        }
                                        strncat(concatenatedKey, ".", sizeof(concatenatedKey) - strlen(concatenatedKey) - 1);
                                        len++; // Account for the '.'

                                        if (len + strlen(token) >= sizeof(concatenatedKey))
                                        {
                                            T2Error("concatenatedKey buffer overflow: path too long\n");
                                            if (parameterName)
                                            {
                                                free(parameterName);
                                            }
                                            if (parameterWild)
                                            {
                                                free(parameterWild);
                                            }
                                            return T2ERROR_FAILURE;
                                        }
                                        strncat(concatenatedKey, token, sizeof(concatenatedKey) - strlen(concatenatedKey) - 1);
                                    }
                                    else
                                    {
                                        if (strlen(token) >= sizeof(concatenatedKey))
                                        {
                                            T2Error("concatenatedKey buffer overflow: token too long\n");
                                            if (parameterName)
                                            {
                                                free(parameterName);
                                            }
                                            if (parameterWild)
                                            {
                                                free(parameterWild);
                                            }
                                            return T2ERROR_FAILURE;
                                        }
                                        strcpy(concatenatedKey, token);
                                    }
                                    // Handle nested object creation only after the first index is done
                                    if (firstIndexHandled && nextToken != NULL && !isdigit(nextToken[0]))
                                    {
                                        cJSON *nestedObject = cJSON_GetObjectItem(currentObject, concatenatedKey);
                                        if (nestedObject == NULL)
                                        {
                                            nestedObject = cJSON_CreateObject();
                                            if (nestedObject == NULL)
                                            {
                                                T2Error("cJSON_CreateObject failed.. nestedObject is NULL \n");
                                                if (parameterName)
                                                {
                                                    free(parameterName);
                                                }
                                                if (parameterWild)
                                                {
                                                    free(parameterWild);
                                                }
                                                return T2ERROR_FAILURE;
                                            }
                                            cJSON_AddItemToObject(currentObject, concatenatedKey, nestedObject);
                                        }
                                        currentObject = nestedObject;
                                        concatenatedKey[0] = '\0';
                                    }
                                }
                                token = nextToken;
                            } // end of while

                            if (parameterName)
                            {
                                free(parameterName);    // Free if allocated
                            }
                            if (parameterWild)
                            {
                                free(parameterWild);    // Free if allocated
                            }
                            isTableEmpty = false;
                        }
                    } // end of for
                } // Table not NULL

                if (isNewPattern && !isTableEmpty)
                {
                    cJSON_AddItemToArray(valArray, arrayItem);
                }
                else if (isTableEmpty && isNewPattern && arrayItem)
                {
                    cJSON_Delete(arrayItem);
                    arrayItem = NULL;
                }
            }
            else
#endif
            {
                cJSON *valList = NULL;
                cJSON *valItem = NULL;
                int valIndex = 0;
                bool isTableEmpty = true;
                cJSON *arrayItem = cJSON_CreateObject();
                if (arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed.. arrayItem is NULL \n");
                    return T2ERROR_FAILURE;
                }
                cJSON_AddItemToObject(arrayItem, param->name, valList = cJSON_CreateArray());
                for (; valIndex < paramValCount; valIndex++)
                {
                    if (paramValues[valIndex])
                    {
                        if (param->reportEmptyParam || !checkForEmptyString(paramValues[0]->parameterValue))
                        {
                            valItem = cJSON_CreateObject();
                            if (valItem == NULL)
                            {
                                T2Error("cJSON_CreateObject failed.. valItem is NULL \n");
                                cJSON_Delete(arrayItem);
                                return T2ERROR_FAILURE;
                            }
                            if (param->trimParam)
                            {
                                trimLeadingAndTrailingws(paramValues[valIndex]->parameterValue);
                            }
                            if (param->regexParam != NULL)
                            {
                                regex_t regpattern;
                                int rc = 0;
                                size_t nmatch = 1;
                                regmatch_t pmatch[2];
                                char string[256] = {'\0'};
                                rc = regcomp(&regpattern, param->regexParam, REG_EXTENDED);
                                if (rc != 0)
                                {
                                    T2Warning("regcomp() failed, returning nonzero (%d)\n", rc);
                                }
                                else
                                {
                                    T2Debug("regcomp() successful, returning value (%d)\n", rc);
                                    rc = regexec(&regpattern, paramValues[valIndex]->parameterValue, nmatch, pmatch, 0);
                                    if (rc != 0)
                                    {
                                        T2Warning("regexec() failed, Failed to match '%s' with '%s',returning %d.\n", paramValues[valIndex]->parameterValue, param->regexParam, rc);
                                        free(paramValues[valIndex]->parameterValue);
                                        paramValues[valIndex]->parameterValue = strdup("");
                                    }
                                    else
                                    {
                                        T2Debug("regexec successful, Match is found %.*s\n", pmatch[0].rm_eo - pmatch[0].rm_so, &paramValues[valIndex]->parameterValue[pmatch[0].rm_so]);
                                        sprintf(string, "%.*s", pmatch[0].rm_eo - pmatch[0].rm_so, &paramValues[valIndex]->parameterValue[pmatch[0].rm_so]);
                                        free(paramValues[valIndex]->parameterValue);
                                        paramValues[valIndex]->parameterValue = strdup(string);
                                    }
                                    regfree(&regpattern);
                                }
                            }

#ifdef SUPPORT_TYPING_FIELDS
                            if (addTypedParamValueToObject(valItem, paramValues[valIndex]->parameterName, paramValues[valIndex]) == NULL)
                            {
                                T2Error("addTypedParamValueToObject failed.\n");
#else
                            if (cJSON_AddStringToObject(valItem, paramValues[valIndex]->parameterName, paramValues[valIndex]->parameterValue) == NULL)
                            {
                                T2Error("cJSON_AddStringToObject failed\n");
#endif
                                cJSON_Delete(arrayItem);
                                cJSON_Delete(valItem);
                                return T2ERROR_FAILURE;
                            }
                            cJSON_AddItemToArray(valList, valItem);
                            isTableEmpty = false;
                        }
                    }
                }

                if (!isTableEmpty)
                {
                    cJSON_AddItemToArray(valArray, arrayItem);
                }
                else
                {
                    cJSON_free(arrayItem);
                }
            }
        }
    }
    T2Debug("%s --Out \n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

T2ERROR encodeStaticParamsInJSON(cJSON *valArray, Vector *staticParamList)
{
    T2Debug("%s ++in \n", __FUNCTION__);
    if(valArray == NULL || staticParamList == NULL)
    {
        T2Error("Invalid or NULL Arguments\n");
        return T2ERROR_INVALID_ARGS;
    }

    size_t index = 0;
    cJSON *arrayItem = NULL;
    for(; index < Vector_Size(staticParamList); index++)
    {
        StaticParam *sparam = (StaticParam *)Vector_At(staticParamList, index);
        if(sparam)
        {
            if(sparam->name == NULL || sparam->value == NULL )
            {
                continue ;
            }
            arrayItem = cJSON_CreateObject();
            if(arrayItem == NULL)
            {
                T2Error("cJSON_CreateObject failed.. arrayItem is NULL \n");
                return T2ERROR_FAILURE;
            }
            if(cJSON_AddStringToObject(arrayItem, sparam->name, sparam->value) == NULL)
            {
                T2Error("cJSON_AddStringToObject failed.\n");
                cJSON_Delete(arrayItem);
                return T2ERROR_FAILURE;
            }
            cJSON_AddItemToArray(valArray, arrayItem);
        }
    }

    T2Debug("%s --Out \n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

T2ERROR encodeGrepResultInJSON(cJSON *valArray, Vector *grepMarkerList)
{
    T2Debug("%s ++in \n", __FUNCTION__);
    if(valArray == NULL || grepMarkerList == NULL)
    {
        T2Error("Invalid or NULL Arguments\n");
        return T2ERROR_INVALID_ARGS;
    }

    size_t index = 0;
    cJSON *arrayItem = NULL;
    for(; index < Vector_Size(grepMarkerList); index++)
    {
        GrepMarker* grepMarker = (GrepMarker *)Vector_At(grepMarkerList, index);
        if (!grepMarker)
        {
            continue;
        }

        switch(grepMarker->mType)
        {
        case MTYPE_COUNTER:
            if(grepMarker->u.count > 0)
            {
                char stringValue[10] = {'\0'};
                sprintf(stringValue, "%d", grepMarker->u.count);
                arrayItem = cJSON_CreateObject();
                if(arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed .. arrayItem is NULL\n");
                    return T2ERROR_FAILURE;
                }

                if(cJSON_AddStringToObject(arrayItem, grepMarker->markerName, stringValue) == NULL)
                {
                    T2Error("cJSON_AddStringToObject failed\n");
                    cJSON_Delete(arrayItem);
                    return T2ERROR_FAILURE;
                }
                cJSON_AddItemToArray(valArray, arrayItem);
                T2Debug("Marker value for : %s is %d\n", grepMarker->markerName, grepMarker->u.count);
                grepMarker->u.count = 0;
            }
            break;

        case MTYPE_ACCUMULATE:
            if(grepMarker->u.accumulatedValues != NULL && Vector_Size(grepMarker->u.accumulatedValues))
            {
                arrayItem = cJSON_CreateObject();
                if(arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed .. arrayItem is NULL\n");
                    return T2ERROR_FAILURE;
                }
                cJSON *vectorToarray = cJSON_CreateArray();
                if(vectorToarray == NULL)
                {
                    T2Error("cJSON_CreateArray failed .. vectorToarray is NULL\n");
                    cJSON_Delete(arrayItem);
                    return T2ERROR_FAILURE;
                }

                Vector* regaccumulateValues = NULL;
                if(grepMarker->regexParam != NULL)
                {
                    regex_t regpattern;
                    int rc = 0;
                    size_t nmatch = 1;
                    regmatch_t pmatch[2];
                    char string[MAX_ACCUMULATE + 1][256];
                    memset(string, '\0', sizeof(string));
                    rc = regcomp(&regpattern, grepMarker->regexParam, REG_EXTENDED);
                    if(rc != 0)
                    {
                        T2Warning("regcomp() failed, returning nonzero (%d)\n", rc);
                    }
                    else
                    {
                        T2Debug("regcomp() successful, returning value (%d)\n", rc);
                        Vector_Create(&regaccumulateValues);
                        for(size_t i = 0; i < Vector_Size(grepMarker->u.accumulatedValues); i++)
                        {
                            char* stringValue = (char*)Vector_At(grepMarker->u.accumulatedValues, i);
                            if (stringValue)
                            {
                                if(grepMarker->trimParam)
                                {
                                    trimLeadingAndTrailingws(stringValue);
                                }
                                rc = regexec(&regpattern, stringValue, nmatch, pmatch, 0);
                                if(strcmp(stringValue, "maximum accumulation reached") == 0)
                                {
                                    sprintf(string[i], "%s", stringValue);
                                }
                                else if(rc != 0)
                                {
                                    T2Warning("regexec() failed, Failed to match '%s' with '%s',returning %d.\n", stringValue, grepMarker->regexParam, rc);
                                    sprintf(string[i], "%s", "");
                                }
                                else
                                {
                                    T2Debug("regexec successful, Match is found %.*s\n", pmatch[0].rm_eo - pmatch[0].rm_so, &stringValue[pmatch[0].rm_so]);
                                    // Bounds check: ensure match length doesn't exceed buffer
                                    int matchLen = pmatch[0].rm_eo - pmatch[0].rm_so;
                                    if (matchLen >= (int)sizeof(string[0]))
                                    {
                                        T2Warning("Regex match too long: %d bytes, truncating to %zu\n", matchLen, sizeof(string[0]) - 1);
                                        matchLen = sizeof(string[0]) - 1;
                                    }
                                    snprintf(string[i], sizeof(string[i]), "%.*s", matchLen, &stringValue[pmatch[0].rm_so]);
                                }
                                Vector_PushBack(regaccumulateValues, string[i]);
                            }
                        }
                        regfree(&regpattern);
                    }
                }
                if(regaccumulateValues != NULL && Vector_Size(regaccumulateValues) > 0)
                {
                    convertVectorToJson(vectorToarray, regaccumulateValues);
                }
                else
                {
                    convertVectorToJson(vectorToarray, grepMarker->u.accumulatedValues);
                }
                Vector_Clear(grepMarker->u.accumulatedValues, freeAccumulatedParam);
                cJSON_AddItemToObject(arrayItem, grepMarker->markerName, vectorToarray);
                // Add timestamp support for MTYPE_ACCUMULATE
                if((grepMarker->reportTimestampParam == REPORTTIMESTAMP_UNIXEPOCH) && (grepMarker->accumulatedTimestamp != NULL) && (Vector_Size(grepMarker->accumulatedTimestamp) > 0))
                {
                    // Populate markerName_CT if not already set
                    if(grepMarker->markerName_CT == NULL)
                    {
                        char buf[512];
                        snprintf(buf, sizeof(buf), "%s_CT", grepMarker->markerName);
                        grepMarker->markerName_CT = strdup(buf);
                    }

                    cJSON *TimevectorToarray = cJSON_CreateArray();
                    if(TimevectorToarray == NULL)
                    {
                        T2Error("cJSON_CreateArray failed .. TimevectorToarray is NULL\n");
                        cJSON_Delete(arrayItem);
                        if(regaccumulateValues != NULL)
                        {
                            Vector_Clear(regaccumulateValues, NULL);
                            free(regaccumulateValues);
                        }
                        return T2ERROR_FAILURE;
                    }
                    convertVectorToJson(TimevectorToarray, grepMarker->accumulatedTimestamp);
                    T2Debug("convertVectorToJson is successful for timestamps\n");
                    Vector_Clear(grepMarker->accumulatedTimestamp, freeAccumulatedParam);
                    cJSON_AddItemToObject(arrayItem, grepMarker->markerName_CT, TimevectorToarray);
                }

                cJSON_AddItemToArray(valArray, arrayItem);
                char *temp = cJSON_Print(vectorToarray);
                if(temp)
                {
                    T2Debug("Marker value Array for : %s is %s\n", grepMarker->markerName, temp);
                    free(temp);
                }
                if(regaccumulateValues != NULL)
                {
                    Vector_Clear(regaccumulateValues, NULL);
                    free(regaccumulateValues);
                }
            }
            break;

        case MTYPE_SSV:
            /* The integration collector omits a sole zero value. */
            if(grepMarker->u.markerValue && strcmp(grepMarker->u.markerValue, "0") == 0)
            {
                free(grepMarker->u.markerValue);
                grepMarker->u.markerValue = NULL;
                break;
            }
            /* Fall through: SSV uses the community string encoder and reset. */
        case MTYPE_ABSOLUTE:
        default:
            if(grepMarker->u.markerValue != NULL)
            {
                arrayItem = cJSON_CreateObject();
                if(arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed.. arrayItem is NULL\n");
                    return T2ERROR_FAILURE;
                }
                if(grepMarker->trimParam)
                {
                    trimLeadingAndTrailingws(grepMarker->u.markerValue);
                }
                if(grepMarker->regexParam != NULL)
                {
                    if(applyRegexToValue(&grepMarker->u.markerValue, grepMarker->regexParam) != T2ERROR_SUCCESS)
                    {
                        T2Error("Failed to apply regex to grep marker value\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                if(cJSON_AddStringToObject(arrayItem, grepMarker->markerName, grepMarker->u.markerValue) == NULL)
                {
                    T2Error("cJSON_AddStringToObject failed\n");
                    cJSON_Delete(arrayItem);
                    return T2ERROR_FAILURE;
                }
                cJSON_AddItemToArray(valArray, arrayItem);
                T2Debug("Marker value for : %s is %s\n", grepMarker->markerName, grepMarker->u.markerValue);
                free(grepMarker->u.markerValue);
                grepMarker->u.markerValue = NULL;
            }
        }
    }
    T2Debug("%s --Out \n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

T2ERROR encodeTopResultInJSON(cJSON *valArray, Vector *topMarkerList)
{
    T2Debug("%s ++in \n", __FUNCTION__);
    if(valArray == NULL || topMarkerList == NULL)
    {
        T2Error("Invalid or NULL Arguments\n");
        return T2ERROR_INVALID_ARGS;
    }

    size_t index = 0;
    cJSON *arrayItem = NULL;
    for(; index < Vector_Size(topMarkerList); index++)
    {
        TopMarker* topMarker = (TopMarker *)Vector_At(topMarkerList, index);
        if (!topMarker)
        {
            continue;
        }

        // Handle Load Average case (single value)
        if(topMarker->loadAverage != NULL)
        {
            arrayItem = cJSON_CreateObject();
            if(arrayItem == NULL)
            {
                T2Error("cJSON_CreateObject failed.. arrayItem is NULL\n");
                return T2ERROR_FAILURE;
            }

            // Create a working copy for processing
            char* workingValue = strdup(topMarker->loadAverage);
            if(workingValue == NULL)
            {
                T2Error("Failed to duplicate load average value\n");
                cJSON_Delete(arrayItem);
                return T2ERROR_FAILURE;
            }

            // Apply trimming if specified
            if(topMarker->trimParam)
            {
                trimLeadingAndTrailingws(workingValue);
            }

            // Apply regex processing if specified
            if(topMarker->regexParam != NULL)
            {
                if(applyRegexToValue(&workingValue, topMarker->regexParam) != T2ERROR_SUCCESS)
                {
                    T2Error("Failed to apply regex to top marker value\n");
                    cJSON_Delete(arrayItem);
                    free(workingValue);
                    return T2ERROR_FAILURE;
                }
            }

            // Add the load average marker value to JSON with markerName
            if(cJSON_AddStringToObject(arrayItem, topMarker->markerName, workingValue) == NULL)
            {
                T2Error("cJSON_AddStringToObject failed for load average marker\n");
                cJSON_Delete(arrayItem);
                free(workingValue);
                return T2ERROR_FAILURE;
            }

            cJSON_AddItemToArray(valArray, arrayItem);
            T2Debug("Load average marker value for : %s is %s\n", topMarker->searchString, workingValue);

            // Clean up the working copy
            free(workingValue);
        }
        // Handle CPU & Memory package case (both values present)
        else if(topMarker->cpuValue != NULL && topMarker->memValue != NULL)
        {
            // Process CPU Value
            arrayItem = cJSON_CreateObject();
            if(arrayItem == NULL)
            {
                T2Error("cJSON_CreateObject failed for CPU marker.. arrayItem is NULL\n");
                return T2ERROR_FAILURE;
            }

            // Create CPU marker name with prefix
            size_t cpuNameLen = strlen("cpu_") + strlen(topMarker->searchString) + 1;
            char* cpuMarkerName = malloc(cpuNameLen);
            if(cpuMarkerName == NULL)
            {
                T2Error("Failed to allocate memory for CPU marker name\n");
                cJSON_Delete(arrayItem);
                return T2ERROR_FAILURE;
            }
            snprintf(cpuMarkerName, cpuNameLen, "cpu_%s", topMarker->searchString);

            // Create a working copy for CPU processing
            char* cpuWorkingValue = strdup(topMarker->cpuValue);
            if(cpuWorkingValue == NULL)
            {
                T2Error("Failed to duplicate CPU value\n");
                cJSON_Delete(arrayItem);
                free(cpuMarkerName);
                return T2ERROR_FAILURE;
            }

            // Apply trimming if specified
            if(topMarker->trimParam)
            {
                trimLeadingAndTrailingws(cpuWorkingValue);
            }

            // Apply regex processing if specified
            if(topMarker->regexParam != NULL)
            {
                if(applyRegexToValue(&cpuWorkingValue, topMarker->regexParam) != T2ERROR_SUCCESS)
                {
                    T2Error("Failed to apply regex to top marker value\n");
                    cJSON_Delete(arrayItem);
                    free(cpuWorkingValue);
                    free(cpuMarkerName);
                    return T2ERROR_FAILURE;
                }
            }

            // Add the CPU marker value to JSON
            if(cJSON_AddStringToObject(arrayItem, cpuMarkerName, cpuWorkingValue) == NULL)
            {
                T2Error("cJSON_AddStringToObject failed for CPU marker\n");
                cJSON_Delete(arrayItem);
                free(cpuMarkerName);
                free(cpuWorkingValue);
                return T2ERROR_FAILURE;
            }

            cJSON_AddItemToArray(valArray, arrayItem);
            T2Debug("CPU marker value for : %s is %s\n", cpuMarkerName, cpuWorkingValue);

            // Clean up CPU processing resources
            free(cpuMarkerName);
            free(cpuWorkingValue);

            // Process Memory Value
            arrayItem = cJSON_CreateObject();
            if(arrayItem == NULL)
            {
                T2Error("cJSON_CreateObject failed for Memory marker.. arrayItem is NULL\n");
                return T2ERROR_FAILURE;
            }

            // Create Memory marker name with prefix
            size_t memNameLen = strlen("mem_") + strlen(topMarker->searchString) + 1;
            char* memMarkerName = malloc(memNameLen);
            if(memMarkerName == NULL)
            {
                T2Error("Failed to allocate memory for Memory marker name\n");
                cJSON_Delete(arrayItem);
                return T2ERROR_FAILURE;
            }
            snprintf(memMarkerName, memNameLen, "mem_%s", topMarker->searchString);

            // Create a working copy for Memory processing
            char* memWorkingValue = strdup(topMarker->memValue);
            if(memWorkingValue == NULL)
            {
                T2Error("Failed to duplicate Memory value\n");
                cJSON_Delete(arrayItem);
                free(memMarkerName);
                return T2ERROR_FAILURE;
            }

            // Apply trimming if specified
            if(topMarker->trimParam)
            {
                trimLeadingAndTrailingws(memWorkingValue);
            }

            // Apply regex processing if specified
            if(topMarker->regexParam != NULL)
            {
                if(applyRegexToValue(&memWorkingValue, topMarker->regexParam) != T2ERROR_SUCCESS)
                {
                    T2Error("Failed to apply regex to top marker value\n");
                    cJSON_Delete(arrayItem);
                    free(memWorkingValue);
                    free(memMarkerName);
                    return T2ERROR_FAILURE;
                }
            }

            // Add the Memory marker value to JSON
            if(cJSON_AddStringToObject(arrayItem, memMarkerName, memWorkingValue) == NULL)
            {
                T2Error("cJSON_AddStringToObject failed for Memory marker\n");
                cJSON_Delete(arrayItem);
                free(memMarkerName);
                free(memWorkingValue);
                return T2ERROR_FAILURE;
            }

            cJSON_AddItemToArray(valArray, arrayItem);
            T2Debug("Memory marker value for : %s is %s\n", memMarkerName, memWorkingValue);

            // Clean up Memory processing resources
            free(memMarkerName);
            free(memWorkingValue);
        }
        else
        {
            T2Debug("Top marker %s has no valid values to report (loadAverage=%p, cpuValue=%p, memValue=%p)\n",
                    topMarker->searchString ? topMarker->searchString : "unknown",
                    topMarker->loadAverage, topMarker->cpuValue, topMarker->memValue);
        }
    }
    T2Debug("%s --Out \n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

T2ERROR encodeEventMarkersInJSON(cJSON *valArray, Vector *eventMarkerList)
{
    T2Debug("%s ++in \n", __FUNCTION__);
    if(valArray == NULL || eventMarkerList == NULL)
    {
        T2Error("Invalid or NULL Arguments\n");
        return T2ERROR_INVALID_ARGS;
    }
    size_t index = 0;
    cJSON *arrayItem = NULL;
    for(; index < Vector_Size(eventMarkerList); index++)
    {
        EventMarker* eventMarker = (EventMarker *)Vector_At(eventMarkerList, index);
        switch(eventMarker->mType)
        {
        case MTYPE_COUNTER:
            if(eventMarker->u.count > 0)
            {
                char stringValue[10] = {'\0'};
                sprintf(stringValue, "%d", eventMarker->u.count);
                arrayItem = cJSON_CreateObject();
                if(arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed .. arrayItem is NULL\n");
                    return T2ERROR_FAILURE;
                }
                if(eventMarker->trimParam)
                {
                    trimLeadingAndTrailingws(stringValue);
                }
                if(eventMarker->regexParam != NULL)
                {
                    regex_t regpattern;
                    int rc = 0;
                    size_t nmatch = 1;
                    regmatch_t pmatch[2];
                    char string[10] = {'\0'};
                    rc = regcomp(&regpattern, eventMarker->regexParam, REG_EXTENDED);
                    if(rc != 0)
                    {
                        T2Warning("regcomp() failed, returning nonzero (%d)\n", rc);
                    }
                    else
                    {
                        T2Debug("regcomp() successful, returning value (%d)\n", rc);
                        rc = regexec(&regpattern, stringValue, nmatch, pmatch, 0);
                        if(rc != 0)
                        {
                            T2Warning("regexec() failed, Failed to match '%s' with '%s',returning %d.\n", stringValue, eventMarker->regexParam, rc);
                            strncpy(stringValue, "", 1);
                        }
                        else
                        {
                            T2Debug("regexec successful, Match is found %.*s\n", pmatch[0].rm_eo - pmatch[0].rm_so, &stringValue[pmatch[0].rm_so]);
                            // Bounds check: ensure match length doesn't exceed buffer
                            int matchLen = pmatch[0].rm_eo - pmatch[0].rm_so;
                            if (matchLen >= (int)sizeof(string))
                            {
                                T2Warning("Regex match too long: %d bytes, truncating to %zu\n", matchLen, sizeof(string) - 1);
                                matchLen = sizeof(string) - 1;
                            }
                            snprintf(string, sizeof(string), "%.*s", matchLen, &stringValue[pmatch[0].rm_so]);
                            strncpy(stringValue, string, strlen(string) + 1);
                        }
                        regfree(&regpattern);
                    }
                }

                if (eventMarker->alias)
                {
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->alias, stringValue) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }

                }
                else
                {
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->markerName, stringValue) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                if(eventMarker->reportTimestampParam == REPORTTIMESTAMP_UNIXEPOCH)
                {
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->markerName_CT, eventMarker->timestamp) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                cJSON_AddItemToArray(valArray, arrayItem);
                T2Debug("Marker value for : %s is %d\n", eventMarker->markerName, eventMarker->u.count);
                eventMarker->u.count = 0;
            }
            break;

        case MTYPE_ACCUMULATE:
            if( eventMarker->u.accumulatedValues != NULL && Vector_Size(eventMarker->u.accumulatedValues))
            {
                arrayItem = cJSON_CreateObject();
                if(arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed .. arrayItem is NULL\n");
                    return T2ERROR_FAILURE;
                }
                cJSON *vectorToarray = cJSON_CreateArray();
                if(vectorToarray == NULL)
                {
                    T2Error("cJSON_CreateArray failed .. vectorToarray is NULL\n");
                    cJSON_Delete(arrayItem);
                    return T2ERROR_FAILURE;
                }
                if(eventMarker->trimParam)
                {
                    size_t i;
                    for(i = 0; i < Vector_Size(eventMarker->u.accumulatedValues); i++)
                    {
                        char* stringValue = (char*)Vector_At(eventMarker->u.accumulatedValues, i);
                        trimLeadingAndTrailingws(stringValue);
                    }
                }
                Vector* regaccumulateValues = NULL;
                if(eventMarker->regexParam != NULL)
                {
                    regex_t regpattern;
                    int rc = 0;
                    size_t nmatch = 1;
                    regmatch_t pmatch[2];
                    char string[MAX_ACCUMULATE + 1][256];
                    memset(string, '\0', sizeof(string));
                    rc = regcomp(&regpattern, eventMarker->regexParam, REG_EXTENDED);
                    if(rc != 0)
                    {
                        T2Warning("regcomp() failed, returning nonzero (%d)\n", rc);
                    }
                    else
                    {
                        T2Debug("regcomp() successful, returning value (%d)\n", rc);
                        Vector_Create(&regaccumulateValues);
                        for(size_t i = 0; i < Vector_Size(eventMarker->u.accumulatedValues); i++)
                        {
                            char* stringValue = (char*)Vector_At(eventMarker->u.accumulatedValues, i);
                            rc = regexec(&regpattern, stringValue, nmatch, pmatch, 0);
                            if(strcmp(stringValue, "maximum accumulation reached") == 0)
                            {
                                sprintf(string[i], "%s", stringValue);
                            }
                            else if(rc != 0)
                            {
                                T2Warning("regexec() failed, Failed to match '%s' with '%s',returning %d.\n", stringValue, eventMarker->regexParam, rc);
                                sprintf(string[i], "%s", "");
                            }
                            else
                            {
                                T2Debug("regexec successful, Match is found %.*s\n", pmatch[0].rm_eo - pmatch[0].rm_so, &stringValue[pmatch[0].rm_so]);
                                sprintf(string[i], "%.*s", pmatch[0].rm_eo - pmatch[0].rm_so, &stringValue[pmatch[0].rm_so]);
                            }
                            Vector_PushBack(regaccumulateValues, string[i]);
                        }
                        regfree(&regpattern);
                    }
                }

                if(regaccumulateValues != NULL && Vector_Size(regaccumulateValues) > 0)
                {
                    convertVectorToJson(vectorToarray, regaccumulateValues);
                }
                else
                {
                    convertVectorToJson(vectorToarray, eventMarker->u.accumulatedValues);
                }
                Vector_Clear(eventMarker->u.accumulatedValues, freeAccumulatedParam);
                T2Debug("eventMarker->reportTimestampParam type is %d \n", eventMarker->reportTimestampParam);

                if(eventMarker->alias)
                {
                    cJSON_AddItemToObject(arrayItem, eventMarker->alias, vectorToarray);
                }
                else
                {
                    cJSON_AddItemToObject(arrayItem, eventMarker->markerName, vectorToarray);
                }
                if(eventMarker->reportTimestampParam == REPORTTIMESTAMP_UNIXEPOCH)
                {
                    cJSON *TimevectorToarray = cJSON_CreateArray();
                    if(TimevectorToarray == NULL)
                    {
                        T2Error("cJSON_CreateArray failed .. TimevectorToarray is NULL\n");
                        cJSON_Delete(arrayItem);
                        if(regaccumulateValues != NULL)
                        {
                            Vector_Clear(regaccumulateValues, NULL);
                            free(regaccumulateValues);
                        }
                        return T2ERROR_FAILURE;
                    }
                    convertVectorToJson(TimevectorToarray, eventMarker->accumulatedTimestamp);
                    T2Debug("convertVectorToJson is successful\n");
                    Vector_Clear(eventMarker->accumulatedTimestamp, freeAccumulatedParam);
                    cJSON_AddItemToObject(arrayItem, eventMarker->markerName_CT, TimevectorToarray);
                }
                cJSON_AddItemToArray(valArray, arrayItem);
                char *temp =  cJSON_Print(vectorToarray);
                if(temp)
                {
                    T2Debug("Marker value Array for : %s is %s\n", eventMarker->markerName, temp);
                    free(temp);
                }
                if(regaccumulateValues != NULL)
                {
                    Vector_Clear(regaccumulateValues, NULL);
                    free(regaccumulateValues);
                }
            }
            break;

        case MTYPE_SSV:
            if(eventMarker->u.ssvValues != NULL && strlen(eventMarker->u.ssvValues))
            {
                arrayItem = cJSON_CreateObject();
                if(arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed .. arrayItem is NULL\n");
                    return T2ERROR_FAILURE;
                }
                if(eventMarker->trimParam)
                {
                    trimLeadingAndTrailingws(eventMarker->u.ssvValues);
                }
                if(eventMarker->regexParam != NULL)
                {
                    if(applyRegexToValue(&eventMarker->u.ssvValues, eventMarker->regexParam) != T2ERROR_SUCCESS)
                    {
                        T2Error("Failed to apply regex to SSV event marker value\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                if(eventMarker->alias)
                {
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->alias, eventMarker->u.ssvValues) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                else
                {
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->markerName, eventMarker->u.ssvValues) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                if(eventMarker->reportTimestampParam == REPORTTIMESTAMP_UNIXEPOCH &&
                   eventMarker->ssvValuesTimestamp != NULL && strlen(eventMarker->ssvValuesTimestamp))
                {
                    if(eventMarker->markerName_CT == NULL)
                    {
                        char timeKey[256] = {'\0'};
                        if(eventMarker->alias != NULL)
                        {
                            snprintf(timeKey, sizeof(timeKey), "%s_CT", eventMarker->alias);
                        }
                        else
                        {
                            snprintf(timeKey, sizeof(timeKey), "%s_CT", eventMarker->markerName);
                        }
                        eventMarker->markerName_CT = strdup(timeKey);
                        if(eventMarker->markerName_CT == NULL)
                        {
                            T2Error("Failed to allocate memory for markerName_CT\n");
                            cJSON_Delete(arrayItem);
                            return T2ERROR_FAILURE;
                        }
                    }
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->markerName_CT, eventMarker->ssvValuesTimestamp) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                cJSON_AddItemToArray(valArray, arrayItem);
                T2Debug("Marker value for : %s is %s\n", eventMarker->markerName, eventMarker->u.ssvValues);
                free(eventMarker->u.ssvValues);
                eventMarker->u.ssvValues = NULL;
                if(eventMarker->ssvValuesTimestamp != NULL)
                {
                    free(eventMarker->ssvValuesTimestamp);
                    eventMarker->ssvValuesTimestamp = NULL;
                }
            }
            else
            {
                if(eventMarker->u.ssvValues != NULL)
                {
                    free(eventMarker->u.ssvValues);
                    eventMarker->u.ssvValues = NULL;
                }
                if(eventMarker->ssvValuesTimestamp != NULL)
                {
                    free(eventMarker->ssvValuesTimestamp);
                    eventMarker->ssvValuesTimestamp = NULL;
                }
            }
            break;

        case MTYPE_ABSOLUTE:
        default:
            if(eventMarker->u.markerValue != NULL)
            {
                if(!eventMarker->reportEmptyParam && isEmptyMarkerValue(eventMarker->u.markerValue))
                {
                    T2Debug("Skipping empty/\"NULL\" marker value for : %s\n", eventMarker->markerName);
                    free(eventMarker->u.markerValue);
                    eventMarker->u.markerValue = NULL;
                    break;
                }
                arrayItem = cJSON_CreateObject();
                if(arrayItem == NULL)
                {
                    T2Error("cJSON_CreateObject failed.. arrayItem is NULL\n");
                    return T2ERROR_FAILURE;
                }
                if(eventMarker->trimParam)
                {
                    trimLeadingAndTrailingws(eventMarker->u.markerValue);
                }
                if(eventMarker->regexParam != NULL)
                {
                    regex_t regpattern;
                    int rc = 0;
                    size_t nmatch = 1;
                    regmatch_t pmatch[2];
                    char string[256] = {'\0'};
                    rc = regcomp(&regpattern, eventMarker->regexParam, REG_EXTENDED);
                    if(rc != 0)
                    {
                        T2Warning("regcomp() failed, returning nonzero (%d)\n", rc);
                    }
                    else
                    {
                        T2Debug("regcomp() successful, returning value (%d)\n", rc);
                        rc = regexec(&regpattern, eventMarker->u.markerValue, nmatch, pmatch, 0);
                        if(rc != 0)
                        {
                            T2Warning("regexec() failed, Failed to match '%s' with '%s',returning %d.\n", eventMarker->u.markerValue, eventMarker->regexParam, rc);
                            free(eventMarker->u.markerValue);
                            eventMarker->u.markerValue = strdup("");
                        }
                        else
                        {
                            T2Debug("regexec successful, Match is found %.*s\n", pmatch[0].rm_eo - pmatch[0].rm_so, &eventMarker->u.markerValue[pmatch[0].rm_so]);
                            sprintf(string, "%.*s", pmatch[0].rm_eo - pmatch[0].rm_so, &eventMarker->u.markerValue[pmatch[0].rm_so]);
                            free(eventMarker->u.markerValue);
                            eventMarker->u.markerValue = strdup(string);
                        }
                        regfree(&regpattern);
                    }
                }
                if (eventMarker->alias)
                {
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->alias, eventMarker->u.markerValue) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                else
                {
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->markerName, eventMarker->u.markerValue) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                if(eventMarker->reportTimestampParam == REPORTTIMESTAMP_UNIXEPOCH)
                {
                    if(cJSON_AddStringToObject(arrayItem, eventMarker->markerName_CT, eventMarker->timestamp) == NULL)
                    {
                        T2Error("cJSON_AddStringToObject failed\n");
                        cJSON_Delete(arrayItem);
                        return T2ERROR_FAILURE;
                    }
                }
                cJSON_AddItemToArray(valArray, arrayItem);
                T2Debug("Marker value for : %s is %s\n", eventMarker->markerName, eventMarker->u.markerValue);
                free(eventMarker->u.markerValue);
                eventMarker->u.markerValue = NULL;
            }
        }
    }
    T2Debug("%s --Out \n", __FUNCTION__);
    return T2ERROR_SUCCESS;

}

T2ERROR prepareJSONReport(cJSON* jsonObj, char** reportBuff)
{
    if(jsonObj == NULL)
    {
        T2Error("jsonObj is NULL\n");
        return T2ERROR_INVALID_ARGS;
    }
    T2Debug("%s ++in\n", __FUNCTION__);
    *reportBuff = cJSON_PrintUnformatted(jsonObj);
    if(*reportBuff == NULL)
    {
        T2Error("Failed to get unformatted json\n");
        return T2ERROR_FAILURE;
    }
    T2Debug("%s --Out\n", __FUNCTION__);
    return T2ERROR_SUCCESS;
}

char *prepareHttpUrl(T2HTTP *http)
{
    if(http == NULL)
    {
        T2Error("Http parameters are NULL\n");
        return NULL;
    }
    CURL *curl = curl_easy_init();
    if(curl == NULL)
    {
        T2Error("Curl init failed Response is NULL\n");
        return NULL;
    }
    char *httpUrl = strdup(http->URL);
    T2Debug("%s: Default URL: %s \n", __FUNCTION__, httpUrl);

    if (http->RequestURIparamList && http->RequestURIparamList->count)
    {
        unsigned int index = 0;
        int params_len = 0;
        char *url_params = NULL;
        char *temp_params = NULL;
        char *temp_url = NULL;

        for(; index < http->RequestURIparamList->count; index++)
        {
            HTTPReqParam * httpParam = (HTTPReqParam *)(Vector_At)(http->RequestURIparamList, index);
            char *httpParamVal = NULL;
            char *paramValue = NULL;

            if (httpParam->HttpValue)		//Static parameter
            {
                httpParamVal = curl_easy_escape(curl, httpParam->HttpValue, 0);
            }
            else				//Dynamic parameter
            {
                if(T2ERROR_SUCCESS != getParameterValue(httpParam->HttpRef, &paramValue))
                {
                    T2Error("Failed to retrieve param : %s\n", httpParam->HttpRef);
                    continue;
                }
                else
                {
                    if (paramValue[0] == '\0')
                    {
                        free(paramValue);
                        T2Error("Param value is empty for : %s\n", httpParam->HttpRef);
                        continue;
                    }

                    httpParamVal = curl_easy_escape(curl, paramValue, 0);
                    free(paramValue);
                    paramValue = NULL;
                }
            }

            int new_params_len = params_len /* current params length */
                                 + strlen(httpParam->HttpName) /* Length of parameter 'Name' */ + strlen("=")
                                 + strlen("&") /* Add '&' for next paramter */ + 1;
            if(httpParamVal)
            {
                new_params_len += strlen(httpParamVal);
            }
            temp_params = realloc(url_params, new_params_len);
            if(temp_params == NULL)
            {
                T2Error("Unable to allocate %d bytes of memory at Line %d on %s \n", new_params_len, __LINE__, __FILE__);
                curl_free(httpParamVal);
                // Free url_params to avoid memory leak before continuing
                if(url_params)
                {
                    free(url_params);
                    url_params = NULL;
                    params_len = 0;  // Reset params_len to match freed state
                }
                continue;
            }
            url_params = temp_params;
            params_len += snprintf(url_params + params_len, new_params_len - params_len, "%s=%s&", httpParam->HttpName, httpParamVal);

            curl_free(httpParamVal);
        }

        if (params_len > 0 && url_params != NULL)
        {
            url_params[params_len - 1] = '\0';

            int url_len = strlen(httpUrl);
            int modified_url_len = url_len + strlen("?") + strlen(url_params) + 1;

            temp_url = realloc(httpUrl, modified_url_len);
            if(temp_url == NULL)
            {
                T2Error("Unable to allocate %d bytes of memory for URL at Line %d on %s \n", modified_url_len, __LINE__, __FILE__);
                free(httpUrl);
                free(url_params);
                curl_easy_cleanup(curl);
                return NULL;
            }
            httpUrl = temp_url;
            snprintf(httpUrl + url_len, modified_url_len - url_len, "?%s", url_params);

        }
        if(url_params)
        {
            free(url_params);
        }
    }

    curl_easy_cleanup(curl);
    T2Debug("%s: Modified URL: %s \n", __FUNCTION__, httpUrl);

    return httpUrl;
}

void tagReportAsCached(char **jsonReport)
{
    if (!jsonReport)
    {
        T2Error("jsonReport is NULL\n");
        return;
    }

    cJSON *jsonReportObj = cJSON_Parse(*jsonReport);
    if (!jsonReportObj)
    {
        T2Error("Failed to parse JSON report\n");
        return;
    }

    cJSON *reportTypeEntry = cJSON_CreateObject();
    if (!reportTypeEntry)
    {
        T2Error("Failed to create REPORT_TYPE object\n");
        destroyJSONReport(jsonReportObj);
        return;
    }
    cJSON_AddStringToObject(reportTypeEntry, "REPORT_TYPE", "CACHED");
    cJSON *searchResult = cJSON_GetObjectItemCaseSensitive(jsonReportObj, "searchResult");
    if (searchResult && cJSON_IsArray(searchResult))
    {
        T2Info("Inserting REPORT_TYPE: CACHED at index 1 of searchResult array\n");
        cJSON_InsertItemInArray(searchResult, 1, reportTypeEntry);
    }
    else
    {
        cJSON *reportArray = cJSON_GetObjectItemCaseSensitive(jsonReportObj, "Report");
        if (reportArray && cJSON_IsArray(reportArray))
        {
            T2Info("Inserting REPORT_TYPE: CACHED at beginning of Report array\n");
            cJSON_InsertItemInArray(reportArray, 0, reportTypeEntry);
        }
        else
        {
            T2Error("Neither 'searchResult' nor 'Report' arrays found in the JSON\n");
            destroyJSONReport(reportTypeEntry);
            destroyJSONReport(jsonReportObj);
            return;
        }
    }

    char *updatedJsonReport = cJSON_PrintUnformatted(jsonReportObj);
    if (updatedJsonReport)
    {
        free(*jsonReport);  // Freeing the old report only after the new one is generated
        *jsonReport = updatedJsonReport;
    }

    destroyJSONReport(jsonReportObj);
}

#ifdef GTEST_ENABLE
typedef bool (*checkForEmptyStringFunc)(char *);
typedef T2ERROR (*applyRegexToValueFunc)(char **, const char *);

checkForEmptyStringFunc checkForEmptyStringCallback(void)
{
    return checkForEmptyString;
}

applyRegexToValueFunc applyRegexToValueCallback(void)
{
    return applyRegexToValue;
}
#endif
