// Included after the patched access_point.c so the reference is the actual
// driver. Emit a Blood test in a temporary package, never in a game's SDK.
static const char *boolean(bool b) { return b ? "true" : "false"; }

// Each letter is a one-byte SSID. Profiles a and b are saved; a was tried
// last. The first BSSID has the supplied signal and history, the second is
// always at -45 dBm with no failures.
static void compare_scan(unsigned laps, int dbm, unsigned strikes, unsigned age,
                         const char *ssids) {
    forget_all();
    WifiData->stats[WSTAT_HW_1B5] = laps;
    WifiData->aplist[0].rssi = dbm;
    wifi_bad[0].bssid[5] = 1;
    wifi_bad[0].at = sim_time() - age;
    wifi_bad[0].strikes = strikes;
    wifi_last_ssid[0] = 'a';
    wifi_last_ssid_len = 1;
    size_t n = strlen(ssids);
    for (size_t i = 0; i < 2; i++) {
        WifiData->aplist[i].flags = i < n ? WFLAG_APDATA_ACTIVE : 0;
        if (i < n) WifiData->aplist[i].ssid[0] = ssids[i];
    }

    Wifi_AccessPoint picked;
    int profile = Wifi_ChooseAPFromWFC(&picked);
    printf("    assert wifi_step([");
    for (size_t i = 0; i < n; i++) {
        printf("%sHeardAp { saved: %s, last_network: %s, dbm: %di32, "
               "strikes: %uu32, failed_at: %uu32 }", i ? ", " : "",
               boolean(ssids[i] == 'a' || ssids[i] == 'b'), boolean(ssids[i] == 'a'),
               WifiData->aplist[i].rssi, i ? 0u : strikes, i ? 0u : wifi_bad[0].at);
    }
    printf("], %uu32, %uu32, %s, false, false) == ", sim_time(), laps,
           boolean(WifiData->curMode == WIFIMODE_SCAN));
    if (profile < 0) puts(".Wait");
    else printf(".Try(%d)\n", picked.bssid[5] - 1);
}

void sim_address(bool present);
static void compare_attempt(unsigned previous, unsigned elapsed, int held, int mode, bool address) {
    forget_all();
    wifi_bad[0].strikes = previous;
    wifi_bad[0].bssid[5] = WifiData->curAp.bssid[5] = 1;
    wifi_trying = true;
    wifi_was_up = held >= 0;
    wifi_tried_at = sim_time() - elapsed;
    if (wifi_was_up) wifi_up_at = sim_time() - held;
    WifiData->curMode = mode;
    sim_address(address);
    wifi_judge();
    const Wifi_BadAp *bad = wifi_find_bad(WifiData->curAp.bssid);
    printf("    assert wifi_strikes(%uu32, %uu32, ", previous, elapsed);
    if (held < 0) printf(".None");
    else printf(".Some(%du32)", held);
    printf(", %s, %s) == %uu32\n", boolean(mode == WIFIMODE_CANNOTCONNECT),
           boolean(mode == WIFIMODE_CONNECTED && address), bad ? bad->strikes : 0u);
}

void compare_choices(void) {
    WifiData->reqFlags = WFLAG_REQ_DSI_MODE;
    WifiData->wfc_number_of_configs = 2;
    for (int i = 0; i < 2; i++) {
        WifiData->wfc[i].ssid_len = 1;
        WifiData->wfc[i].ssid[0] = 'a' + i;
        WifiData->aplist[i].ssid_len = 1;
        WifiData->aplist[i].bssid[5] = i + 1;
        WifiData->aplist[i].rssi = -45;
    }

    puts("namespace nds\ntest \"the Blood scan agrees with DSWifi\" {");
    WifiData->curMode = WIFIMODE_NORMAL;
    compare_scan(4, -40, 0, 0, "a"); // stale scan
    WifiData->curMode = WIFIMODE_SCAN;
    compare_scan(0, -40, 0, 0, "a");
    compare_scan(1, -60, 0, 0, "a");
    compare_scan(3, -61, 0, 0, "a");
    compare_scan(4, -61, 0, 0, "a");
    compare_scan(4, -45, 0, 0, "aa"); // tie
    compare_scan(4, -70, 0, 0, "aa"); // stronger on the same network
    compare_scan(4, -70, 0, 0, "ab"); // stronger on another saved network
    compare_scan(4, -70, 0, 0, "ax"); // not saved
    compare_scan(4, -30, 0, 0, "ba"); // preferred network heard second
    compare_scan(4, -30, 0, 0, "xb"); // only the second is saved
    compare_scan(4, -30, 0, 0, "x");
    compare_scan(4, -30, 0, 0, "");
    const unsigned wait[] = { 0, 0, 2, 4, 8, 15 };
    const unsigned avoid[] = { 0, 0, 30, 60, 120, 300 };
    compare_scan(4, -30, 1, 0, "aa");
    for (int n = 2; n <= 5; n++) {
        compare_scan(4, -30, n, wait[n] - 1, "a");
        compare_scan(4, -30, n, wait[n], "a");
        compare_scan(4, -30, n, avoid[n] - 1, "aa");
        compare_scan(4, -30, n, avoid[n], "aa");
    }
    puts("}\n\ntest \"the Blood failure count agrees with DSWifi\" {");
    compare_attempt(0, 2, -1, WIFIMODE_CANNOTCONNECT, false);
    compare_attempt(1, 2, -1, WIFIMODE_CANNOTCONNECT, false);
    compare_attempt(0, 3, -1, WIFIMODE_CANNOTCONNECT, false);
    compare_attempt(2, 4, -1, WIFIMODE_NORMAL, false);
    compare_attempt(4, 5, -1, WIFIMODE_NORMAL, false);
    compare_attempt(2, 63, 59, WIFIMODE_NORMAL, false);
    compare_attempt(2, 64, 60, WIFIMODE_NORMAL, false);
    compare_attempt(2, 8, 6, WIFIMODE_CONNECTED, true);  // voluntary leave
    compare_attempt(2, 8, 6, WIFIMODE_CONNECTED, false); // address lost
    compare_attempt(2, 8, 6, WIFIMODE_NORMAL, true);    // stale address
    puts("}");
}
