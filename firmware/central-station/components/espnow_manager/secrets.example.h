/*
 * Šablona tajných údajů pro CloudUploader.
 *
 * Při prvním buildu se zkopíruje do secrets.h (ten je v .gitignore).
 * Údaje vyplňuj jen do secrets.h, NIKDY sem: repozitář je veřejný.
 *
 * Prázdné CLOUD_WIFI_SSID nebo CLOUD_URL = nahrávání vypnuté
 * (CloudUploader::upload() vrátí NotConfigured a Wi-Fi vůbec nezapne).
 */
#pragma once

/* Wi-Fi síť (WPA2/WPA3 Personal nebo otevřená; WPA2-Enterprise neumí). */
#define CLOUD_WIFI_SSID     ""
#define CLOUD_WIFI_PASSWORD ""   /* "" = otevřená síť */

/* Celá adresa endpointu včetně CLOUD_PATH_INGEST (common/cloud_proto.hpp),
 * např. "https://canary.<účet>.workers.dev/v1/ingest". */
#define CLOUD_URL           ""

/* Token pro hlavičku "Authorization: Bearer <token>" (Worker secret INGEST_TOKEN). */
#define CLOUD_TOKEN         ""
