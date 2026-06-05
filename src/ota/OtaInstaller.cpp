#include "OtaInstaller.h"
#include "states/mc/State.h"
#include "Context.h"

#define OTA_CHUNK_SIZE 256

OtaInstaller::OtaInstaller(Context *const context) : context(context) {}

OtaInstaller::~OtaInstaller()
{
}

bool OtaInstaller::upgrade(const char *url)
{
    if (state != IDLE && state != ERROR)
    {
        context->logger->println("[OtaInst] Cannot upgrade: state not IDLE/ERROR");
        return false;
    }

    const size_t freeHeap = context->board->getFreeHeap();
    const size_t requiredHeap = 10240; // 10 KB минимум
    if (freeHeap < requiredHeap)
    {
        context->logger->print("[OtaInst] Insufficient free heap: ");
        context->logger->print(freeHeap);
        context->logger->print(" bytes, need at least ");
        context->logger->println(requiredHeap);
        setError(NETWORK_ERROR);
        setState(ERROR);
        return false;
    }

    context->logger->print("[OtaInst] Starting upgrade from URL: ");
    context->logger->println(url);
    setState(DOWNLOADING);
    progress = 0;
    errorCode = NONE;

    if (stateSwitcher)
    {
        stateSwitcher->switchState(StateType::OtaUpdating);
    }

    if (updaterCallback)
    {
        updaterCallback->onUpgradeStart();
    }

    bool success = downloadAndInstall(url);

    if (updaterCallback)
    {
        updaterCallback->onUpgradeEnd(success);
    }

    if (success)
    {
        context->logger->println("[OtaInst] Upgrade ok, rebooting...");
        delay(100);
        ESP.restart();
    }
    else
    {
        context->logger->println("[OtaInst] Upgrade fail");
        setError(UPDATE_FAILED);
        setState(ERROR);
    }

    return success;
}

bool OtaInstaller::downloadAndInstall(const char *url)
{
#if !defined(ESP8266) && !defined(ESP32)
    setError(PLATFORM_UNSUPPORTED);
    setState(ERROR);
    context->logger->println("[OtaInst] Platform unsupported");
    return false;
#endif

    WiFiClient *selectedClient = context->clientProvider->getClient(url);
    if (selectedClient == nullptr)
    {
        context->logger->println("[OtaInst] No WifiClient for OTA");
        return false;
    }

    HTTPClient http;
    if (!http.begin(*selectedClient, url))
    {
        context->logger->println("[OtaInst] http.begin failed");
        return false;
    }

    http.setTimeout(5000);
    context->logger->println("[OtaInst] Sending HTTP GET for firmware...");
    int httpCode = http.GET();
    if (httpCode != HTTP_CODE_OK)
    {
        context->logger->print("[OtaInst] HTTP GET failed, code: ");
        context->logger->println(httpCode);
        http.end();
        return false;
    }

    int totalSize = http.getSize();
    context->logger->print("[OtaInst] Firmware size: ");
    context->logger->print(totalSize);
    context->logger->println(" bytes");

    if (totalSize <= 0)
    {
        context->logger->println("[OtaInst] Invalid firmware size");
        http.end();
        return false;
    }

    size_t otaSize = totalSize;
#if defined(ESP8266)
    // На ESP8266 нужно учитывать свободное место в sketch
    size_t maxSketchSpace = (context->board->getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
    if ((size_t)totalSize > maxSketchSpace)
    {
        context->logger->print("[OtaInst] Firmware too large: ");
        context->logger->print(totalSize);
        context->logger->print(" > max ");
        context->logger->println(maxSketchSpace);
        http.end();
        return false;
    }
    otaSize = totalSize;
#else
    // ESP32 — UPDATE_SIZE_UNKNOWN, Update сам определит
    otaSize = UPDATE_SIZE_UNKNOWN;
#endif

    if (!Update.begin(otaSize, U_FLASH))
    {
        context->logger->println("[OtaInst] Update.begin failed");
        http.end();
        return false;
    }

#if defined(ESP8266)
    // Асинхронный режим для ESP8266 — чтобы yield() работал
    Update.runAsync(true);
#endif

    setState(INSTALLING);
    context->logger->println("[OtaInst] Downloading and installing...");

    WiFiClient *stream = http.getStreamPtr();

#if defined(ESP8266)
    // ESP8266: Update.writeStream() сам вызывает yield() и onProgress()
    // (Updater.cpp строка 579)
    Update.onProgress([this](size_t progressBytes, size_t totalBytes) {
        int newProgress = (totalBytes > 0) ? (progressBytes * 100 / totalBytes) : 0;
        if (newProgress != progress)
        {
            progress = newProgress;
            if (updaterCallback)
            {
                updaterCallback->onUpgradeProgress(progress);
            }
            if (progress % 10 == 0)
            {
                context->logger->print("[OtaInst] Progress: ");
                context->logger->print(progress);
                context->logger->println("%");
            }
        }
    });

    size_t written = Update.writeStream(*stream);
    if (written != (size_t)totalSize)
    {
        context->logger->print("[OtaInst] writeStream wrote ");
        context->logger->print(written);
        context->logger->print(" of ");
        context->logger->println(totalSize);
        http.end();
        return false;
    }
#else
    // ESP32: writeStream() НЕ вызывает onProgress и НЕ вызывает yield(),
    // поэтому используем ручной цикл
    int downloaded = 0;
    int lastReportedProgress = -1;
    uint8_t buf[OTA_CHUNK_SIZE];

    while (downloaded < totalSize)
    {
        size_t available = stream->available();
        if (available > 0)
        {
            size_t toRead = (available > OTA_CHUNK_SIZE) ? OTA_CHUNK_SIZE : available;
            size_t bytesRead = stream->readBytes(buf, toRead);

            size_t written = Update.write(buf, bytesRead);
            if (written != bytesRead)
            {
                context->logger->print("[OtaInst] Update.write failed: wrote ");
                context->logger->print(written);
                context->logger->print(" of ");
                context->logger->println(bytesRead);
                http.end();
                return false;
            }

            downloaded += written;
            progress = (downloaded * 100) / totalSize;

            // Отчитываемся о прогрессе не чаще чем раз в 1%
            if (progress != lastReportedProgress)
            {
                lastReportedProgress = progress;
                if (updaterCallback)
                {
                    updaterCallback->onUpgradeProgress(progress);
                }
                if (progress % 10 == 0)
                {
                    context->logger->print("[OtaInst] Progress: ");
                    context->logger->print(progress);
                    context->logger->println("%");
                }
            }
        }
        else
        {
            // Ждём данные — даём watchdog'у сброситься
            delay(1);
        }

        // Даём системе время на обслуживание WiFi и watchdog
        yield();
    }
#endif

    http.end();

    context->logger->println("[OtaInst] Download complete...");

    if (!Update.end(true))
    {
        context->logger->print("[OtaInst] Update.end failed: ");
        context->logger->println(Update.getError());
        return false;
    }

    progress = 100;
    if (updaterCallback)
    {
        updaterCallback->onUpgradeProgress(100);
    }

    context->logger->println("[OtaInst] Upd successful!");
    return true;
}

void OtaInstaller::reset()
{
    state = IDLE;
    errorCode = NONE;
    progress = 0;
    context->logger->println("[OtaInst] Reset");
}

void OtaInstaller::setState(State newState)
{
    state = newState;
}

const char *OtaInstaller::getError() const
{
    switch (errorCode)
    {
    case NONE:
        return "";
    case NETWORK_ERROR:
        return "Network error";
    case UPDATE_FAILED:
        return "Update failed";
    case PLATFORM_UNSUPPORTED:
        return "Platform unsupported";
    default:
        return "Unknown error";
    }
}

void OtaInstaller::setError(Error code)
{
    errorCode = code;
    context->logger->print("[OtaInst] Error code: ");
    context->logger->println(code);
}

void OtaInstaller::setStateSwitcher(StateSwitcher *switcher)
{
    stateSwitcher = switcher;
}
