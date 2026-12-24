/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2026 RDK Management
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

#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <memory>
#include <string>

extern "C" {
#include "reportprofiles.h"
#include "profile.h"
#include "t2eventreceiver.h"
#include "t2markers.h"
#include "t2collection.h"
#include "t2log_wrapper.h"
#include "msgpack.h"
#include <glib.h>
#include <glib/gi18n.h>	
void test_set_profile_list(Vector *testProfileList);
void test_reset_profile_list(void);
}

#include "test/mocks/SystemMock.h"
#include "test/mocks/FileioMock.h"
#include "test/mocks/rdklogMock.h"
#include "test/mocks/rbusMock.h"
#include "test/mocks/rdkconfigMock.h"
#include "test/mocks/VectorMock.h"
#include "test/bulkdata/SchedulerMock.h"
#include "reportprofileMock.h"

using namespace std;
using ::testing::_;
using ::testing::Return;
using ::testing::StrEq;
using ::testing::Invoke;
// Create global mocks if you need them just like t2markersTest.cpp
FileMock *g_fileIOMock = NULL;
SystemMock * g_systemMock = NULL;
rdklogMock *m_rdklogMock = NULL;
rbusMock *g_rbusMock = NULL;
rdkconfigMock *g_rdkconfigMock = nullptr;
extern VectorMock *g_vectorMock;
extern SchedulerMock *g_schedulerMock;
reportprofileMock* g_reportprofileMock = nullptr;
// Test fixture for reportprofiles
class reportprofilesTestFixture : public ::testing::Test {
protected:
    void SetUp() override {
	g_reportprofileMock = new reportprofileMock();    
        g_systemMock = new SystemMock();
        g_fileIOMock = new FileMock();
        m_rdklogMock = new rdklogMock();
        g_rbusMock = new rbusMock();
        g_vectorMock = new VectorMock();
    }
    void TearDown() override {
	delete g_reportprofileMock;    
        delete g_systemMock;
        delete g_fileIOMock;
        delete m_rdklogMock;
        delete g_rbusMock;
        delete g_vectorMock;
	g_reportprofileMock = nullptr;
        g_systemMock = nullptr;
        g_fileIOMock = nullptr;
        m_rdklogMock = nullptr;
        g_rbusMock = nullptr;
        g_vectorMock = nullptr;
    }
};


TEST_F(reportprofilesTestFixture, ProcessMsgPackBlob_InvalidFormat) {
    struct __msgpack__ msg;
    msg.msgpack_blob = nullptr;
    msg.msgpack_blob_size = 0;
    int ret = __ReportProfiles_ProcessReportProfilesMsgPackBlob(&msg, false);
    EXPECT_EQ(ret, T2ERROR_INVALID_ARGS);
}

TEST_F(reportprofilesTestFixture, ProcessMsgPackBlob_Test1) {
   const char *data = "AQ==";
   gsize decodedDataLen = 0;
   guchar *webConfigString = g_base64_decode(data, &decodedDataLen);

   struct __msgpack__ *msg = (struct __msgpack__*)malloc(sizeof(struct __msgpack__));
   msg->msgpack_blob = (char*)webConfigString;
   msg->msgpack_blob_size = (int)decodedDataLen;

   EXPECT_CALL(*g_vectorMock, Vector_Size(_))
        .Times(::testing::AtMost(1))
        .WillRepeatedly(Return(0)); 
   EXPECT_CALL(*g_vectorMock, Vector_Destroy(_, _)).Times(::testing::AtMost(1))
        .WillRepeatedly(Return(T2ERROR_SUCCESS));

   ReportProfiles_ProcessReportProfilesMsgPackBlob(msg->msgpack_blob, msg->msgpack_blob_size);
}

TEST_F(reportprofilesTestFixture, ProcessReportProfilesBlob_EmptyProfile_T2_TEMP_RP) {
    cJSON *root = cJSON_CreateObject();
    cJSON *profiles = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "profiles", profiles);
    ReportProfiles_ProcessReportProfilesBlob(root, T2_TEMP_RP);
    cJSON_Delete(root);
}

TEST_F(reportprofilesTestFixture, ProcessReportProfilesBlob_EmptyProfile_Normal) {
    cJSON *root = cJSON_CreateObject();
    cJSON *profiles = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "profiles", profiles);
    EXPECT_CALL(*g_vectorMock, Vector_Size(_)).WillRepeatedly(Return(0));
    EXPECT_CALL(*g_vectorMock, Vector_Destroy(_, _)).WillRepeatedly(Return(T2ERROR_SUCCESS));
    ReportProfiles_ProcessReportProfilesBlob(root, T2_RP); // normal, triggers deleteAllReportProfiles
    cJSON_Delete(root);
}

TEST_F(reportprofilesTestFixture, ProcessReportProfilesBlob_AddNewProfile) {
    cJSON *root = cJSON_CreateObject();
    cJSON *profiles = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "profiles", profiles);
    cJSON *profile = cJSON_CreateObject();
    cJSON_AddStringToObject(profile, "name", "newprofile");
    cJSON_AddStringToObject(profile, "hash", "newhash");
    cJSON *value = cJSON_CreateObject();
    cJSON_AddStringToObject(value, "param", "value");
    cJSON_AddItemToObject(profile, "value", value);
    cJSON_AddItemToArray(profiles, profile);

    EXPECT_CALL(*g_reportprofileMock, isRbusEnabled())
     .WillRepeatedly(Return(false));
    EXPECT_CALL(*g_vectorMock, Vector_Size(_)).WillRepeatedly(Return(0));
    EXPECT_CALL(*g_vectorMock, Vector_Destroy(_, _)).WillRepeatedly(Return(T2ERROR_SUCCESS));

    DIR *dir = reinterpret_cast<DIR*>(1);

    EXPECT_CALL(*g_fileIOMock, opendir(_))
           .Times(::testing::AtMost(1))
           .WillRepeatedly(Return(dir));
    EXPECT_CALL(*g_fileIOMock, readdir(_))
           .Times(::testing::AtMost(1))
           .WillRepeatedly(Return((struct dirent *)NULL));
    EXPECT_CALL(*g_fileIOMock, closedir(_))
           .Times(::testing::AtMost(1))
           .WillRepeatedly(Return(0));
    ReportProfiles_ProcessReportProfilesBlob(root, T2_RP);
    cJSON_Delete(root);
}
TEST_F(reportprofilesTestFixture, ProcessReportProfilesMsgPackBlob_NullBlob) {
    ReportProfiles_ProcessReportProfilesMsgPackBlob(NULL,0);
}

class ReportProfilesReconciliationTest : public reportprofilesTestFixture {
protected:
    Vector *profiles = nullptr;

    void SetUp() override {
        reportprofilesTestFixture::SetUp();
        delete g_vectorMock;
        g_vectorMock = nullptr;
        ASSERT_EQ(Vector_Create(&profiles), T2ERROR_SUCCESS);
        test_set_profile_list(profiles);
        ASSERT_EQ(initT2MarkerComponentMap(), T2ERROR_SUCCESS);
        g_schedulerMock = new ::testing::NiceMock<SchedulerMock>();
        EXPECT_CALL(*g_reportprofileMock, isRbusEnabled()).WillRepeatedly(Return(false));
        EXPECT_CALL(*g_fileIOMock, opendir(_)).WillRepeatedly(Return(nullptr));
        EXPECT_CALL(*g_fileIOMock, fopen(_, _)).WillRepeatedly(Return(nullptr));
        EXPECT_CALL(*g_systemMock, unlink(_)).WillRepeatedly(Return(0));
        EXPECT_CALL(*g_systemMock, system(_)).WillRepeatedly(Return(0));
    }

    void TearDown() override {
        test_reset_profile_list();
        Vector_Destroy(profiles, freeProfile);
        clearT2MarkerComponentMap();
        destroyT2MarkerComponentMap();
        delete g_schedulerMock;
        g_schedulerMock = nullptr;
        reportprofilesTestFixture::TearDown();
    }

    void applyProfile(const char *name, const char *hash, bool temporary = T2_RP,
                      bool valid = true, const char *hashKey = "hash") {
        std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_CreateObject(), cJSON_Delete);
        cJSON *entries = cJSON_AddArrayToObject(root.get(), "profiles");
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddItemToArray(entries, entry);
        cJSON_AddStringToObject(entry, "name", name);
        cJSON_AddStringToObject(entry, hashKey, hash);
        cJSON *config = valid ? cJSON_Parse(R"({
            "Protocol":"HTTP","EncodingType":"JSON","ReportingInterval":60,
            "ActivationTimeOut":3600,
            "HTTP":{"URL":"https://collector.example/upload","Compression":"None","Method":"POST"},
            "JSONEncoding":{"ReportFormat":"NameValuePair","ReportTimestamp":"None"},
            "Parameter":[{"type":"event","eventName":"Iteration3Marker","component":"iteration3"}]
        })") : cJSON_CreateObject();
        ASSERT_NE(config, nullptr);
        cJSON_AddItemToObject(entry, "value", config);
        ReportProfiles_ProcessReportProfilesBlob(root.get(), temporary);
    }

    T2ERROR applyMsgpackProfile(const char *name, const char *hash) {
        msgpack_sbuffer buffer;
        msgpack_sbuffer_init(&buffer);
        msgpack_packer packer;
        msgpack_packer_init(&packer, &buffer, msgpack_sbuffer_write);
        auto packString = [&](const char *value) {
            msgpack_pack_str(&packer, strlen(value));
            msgpack_pack_str_body(&packer, value, strlen(value));
        };
        msgpack_pack_map(&packer, 1);
        packString("profiles");
        msgpack_pack_array(&packer, 1);
        msgpack_pack_map(&packer, 3);
        packString("name"); packString(name);
        packString("versionHash"); packString(hash);
        packString("value");
        msgpack_pack_map(&packer, 6);
        packString("Protocol"); packString("HTTP");
        packString("EncodingType"); packString("JSON");
        packString("ReportingInterval"); msgpack_pack_int(&packer, 60);
        packString("Parameter"); msgpack_pack_array(&packer, 0);
        packString("HTTP");
        msgpack_pack_map(&packer, 3);
        packString("URL"); packString("https://collector.example/upload");
        packString("Compression"); packString("None");
        packString("Method"); packString("POST");
        packString("JSONEncoding");
        msgpack_pack_map(&packer, 2);
        packString("ReportFormat"); packString("NameValuePair");
        packString("ReportTimestamp"); packString("None");
        struct __msgpack__ message = {};
        message.msgpack_blob = buffer.data;
        message.msgpack_blob_size = buffer.size;
        T2ERROR result = static_cast<T2ERROR>(__ReportProfiles_ProcessReportProfilesMsgPackBlob(&message, false));
        msgpack_sbuffer_destroy(&buffer);
        return result;
    }
};

// An unchanged hash retains the existing profile without parsing the replacement configuration.
TEST_F(ReportProfilesReconciliationTest, SameHashPreservesExistingProfile) {
    Profile *profile = static_cast<Profile *>(calloc(1, sizeof(Profile)));
    ASSERT_NE(profile, nullptr);
    profile->name = strdup("Iteration3Unchanged");
    profile->hash = strdup("same-hash");
    ASSERT_EQ(addProfile(profile), T2ERROR_SUCCESS);
    cJSON *root = cJSON_Parse(R"({"profiles":[{"name":"Iteration3Unchanged","hash":"same-hash","value":{}}]})");
    ASSERT_NE(root, nullptr);

    ReportProfiles_ProcessReportProfilesBlob(root, T2_RP);
    cJSON_Delete(root);

    ASSERT_EQ(Vector_Size(profiles), 1u);
    EXPECT_EQ(Vector_At(profiles, 0), profile);
    EXPECT_STREQ(profile->hash, "same-hash");
}

// Permanent configurations add, replace changed hashes, and remove profiles omitted by the next update.
TEST_F(ReportProfilesReconciliationTest, PermanentConfigurationAddsUpdatesAndRemovesProfiles) {
    EXPECT_CALL(*g_schedulerMock, registerProfileWithScheduler(StrEq("Iteration3Permanent"), _, _, _, _, _, _, _))
        .Times(2).WillRepeatedly(Return(T2ERROR_SUCCESS));
    EXPECT_CALL(*g_schedulerMock, registerProfileWithScheduler(StrEq("Iteration3Replacement"), _, _, _, _, _, _, _))
        .WillOnce(Return(T2ERROR_SUCCESS));
    EXPECT_CALL(*g_schedulerMock, unregisterProfileFromScheduler(StrEq("Iteration3Permanent")))
        .Times(2).WillRepeatedly(Return(T2ERROR_SUCCESS));

    applyProfile("Iteration3Permanent", "first");
    ASSERT_EQ(Vector_Size(profiles), 1u);
    EXPECT_TRUE(isProfileEnabled("Iteration3Permanent"));
    EXPECT_STREQ(static_cast<Profile *>(Vector_At(profiles, 0))->hash, "first");

    applyProfile("Iteration3Permanent", "second");
    ASSERT_EQ(Vector_Size(profiles), 1u);
    EXPECT_STREQ(static_cast<Profile *>(Vector_At(profiles, 0))->hash, "second");

    applyProfile("Iteration3Replacement", "third");
    ASSERT_EQ(Vector_Size(profiles), 1u);
    EXPECT_STREQ(static_cast<Profile *>(Vector_At(profiles, 0))->name, "Iteration3Replacement");
    EXPECT_FALSE(isProfileEnabled("Iteration3Permanent"));
}

// Temporary updates accept versionHash and do not remove existing permanent profiles or clear on an empty list.
TEST_F(ReportProfilesReconciliationTest, TemporaryConfigurationPreservesPermanentProfiles) {
    applyProfile("Iteration3Permanent", "permanent");
    applyProfile("Iteration3Temporary", "temporary", T2_TEMP_RP, true, "versionHash");
    ASSERT_EQ(Vector_Size(profiles), 2u);
    EXPECT_TRUE(isProfileEnabled("Iteration3Permanent"));
    EXPECT_TRUE(isProfileEnabled("Iteration3Temporary"));
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> empty(cJSON_Parse("{\"profiles\":[]}"), cJSON_Delete);
    ReportProfiles_ProcessReportProfilesBlob(empty.get(), T2_TEMP_RP);
    EXPECT_EQ(Vector_Size(profiles), 2u);
}

// Invalid replacement content preserves the old hash; invalid new content and unsafe names are not installed.
TEST_F(ReportProfilesReconciliationTest, InvalidConfigurationsDoNotReplaceOrAddProfiles) {
    applyProfile("Iteration3Valid", "original");
    ASSERT_EQ(Vector_Size(profiles), 1u);
    Profile *original = static_cast<Profile *>(Vector_At(profiles, 0));
    applyProfile("Iteration3Valid", "changed", T2_RP, false);
    ASSERT_EQ(Vector_Size(profiles), 1u);
    EXPECT_EQ(Vector_At(profiles, 0), original);
    EXPECT_STREQ(original->hash, "original");
    applyProfile("Iteration3Invalid", "invalid", T2_TEMP_RP, false);
    applyProfile("../unsafe", "invalid", T2_TEMP_RP);
    EXPECT_EQ(Vector_Size(profiles), 1u);
}

// MessagePack updates accept versionHash, skip unchanged profiles, replace changed ones, and remove omitted names.
TEST_F(ReportProfilesReconciliationTest, MsgpackConfigurationReconcilesProfileHashes) {
    EXPECT_CALL(*g_schedulerMock, registerProfileWithScheduler(StrEq("Iteration3Binary"), _, _, _, _, _, _, _))
        .Times(2).WillRepeatedly(Return(T2ERROR_SUCCESS));
    EXPECT_CALL(*g_schedulerMock, registerProfileWithScheduler(StrEq("Iteration3BinaryReplacement"), _, _, _, _, _, _, _))
        .WillOnce(Return(T2ERROR_SUCCESS));
    EXPECT_CALL(*g_schedulerMock, unregisterProfileFromScheduler(StrEq("Iteration3Binary")))
        .Times(2).WillRepeatedly(Return(T2ERROR_SUCCESS));
    ASSERT_EQ(applyMsgpackProfile("Iteration3Binary", "first"), T2ERROR_SUCCESS);
    ASSERT_EQ(Vector_Size(profiles), 1u);
    Profile *original = static_cast<Profile *>(Vector_At(profiles, 0));
    EXPECT_STREQ(original->hash, "first");
    ASSERT_EQ(applyMsgpackProfile("Iteration3Binary", "first"), T2ERROR_SUCCESS);
    EXPECT_EQ(Vector_At(profiles, 0), original);
    ASSERT_EQ(applyMsgpackProfile("Iteration3Binary", "second"), T2ERROR_SUCCESS);
    ASSERT_EQ(Vector_Size(profiles), 1u);
    EXPECT_STREQ(static_cast<Profile *>(Vector_At(profiles, 0))->hash, "second");
    ASSERT_EQ(applyMsgpackProfile("Iteration3BinaryReplacement", "third"), T2ERROR_SUCCESS);
    ASSERT_EQ(Vector_Size(profiles), 1u);
    EXPECT_STREQ(static_cast<Profile *>(Vector_At(profiles, 0))->name, "Iteration3BinaryReplacement");
    EXPECT_FALSE(isProfileEnabled("Iteration3Binary"));
}

