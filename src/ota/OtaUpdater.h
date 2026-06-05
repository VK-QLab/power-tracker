#pragma once

#include <Arduino.h>
#include <GSON.h>
#include <GyverDBFile.h>
#include <WiFiClient.h>

#include "util/BuildInfo.h"
#include "db/data.h"
#include "api/WifiAdapter.h"
#include "OtaInstaller.h"
#include "net/WifiClientProvider.h"


class Context;

class OtaUpdater
{
public:
    enum State
    {
        IDLE,
        CHECKING,
        UPDATE_AVAILABLE,
        ERROR
    };

    enum Error
    {
        NONE,
        NETWORK_ERROR,
        HTTP_ERROR,
        JSON_PARSE_ERROR,
        SERVER_URL_NOT_SET,
    };

    static constexpr size_t MAX_URL_LEN = 256;
    // Максимальная длина версии
    static constexpr size_t MAX_VERSION_LEN = 32;

    struct UpdateInfo
    {
        char version[MAX_VERSION_LEN];
        char firmwareUrl[MAX_URL_LEN];
        int buildNumber = 0;
    };

    OtaUpdater(Context *const context);

    void begin();
    void tick();

    void checkForUpdates();
    const UpdateInfo *getAvailableInfo() const;
    void setCheckInterval(const size_t &intervalMs)
    {
        this->checkIntervalMs = intervalMs;
    }
    void setAutoUpgrade(const bool &isEnabled)
    {
        this->autoUpgradeEnabled = isEnabled;
    }
    void setForceCheck(bool force)
    {
        this->forceCheck = force;
    }
    void setForceInstall(bool force)
    {
        this->forceInstall = force;
    }

    State getState() const { return state; }
    Error getError() const { return errorCode; }
    const char *getErrorString() const;

private:
    Context *const context;

    State state = IDLE;
    Error errorCode = NONE;
    ulong lastCheckTime = 0;
    size_t checkIntervalMs = 0;
    bool autoUpgradeEnabled = false;
    bool forceCheck = false;
    bool forceInstall = false;

    UpdateInfo updateInfo;

    static void addUrlParams(const char *url, const char *params, char *out, size_t outSize);

    bool fetchFirmwareInfo(const char *url, gson::ParserStream &parser);
    bool compareVersions(const char *serverVersion, const int &serverBuild);
    void resetUpdateInfo();

    void setState(State newState);
    void setError(Error code);
};
