// Included after the patched access_point.c so the reference is the actual
// driver. Emit a Blood test in a temporary package, never in a game's SDK.
static const char *boolean(bool b) { return b ? "true" : "false"; }

static void compare_scan(unsigned laps, int dbm, unsigned strikes, unsigned age,
                         const char *second) {
    forget_all();
    WifiData->stats[WSTAT_HW_1B5] = laps;
    WifiData->aplist[0].rssi = dbm;
    wifi_bad[0].bssid[5] = 1;
    wifi_bad[0].at = sim_time() - age;
    wifi_bad[0].strikes = strikes;
    wifi_last_ssid[0] = 'a';
    wifi_last_ssid_len = 1;
    WifiData->aplist[1].flags = second ? WFLAG_APDATA_ACTIVE : 0;
    if (second) WifiData->aplist[1].ssid[0] = second[0];

    Wifi_AccessPoint picked;
    int profile = Wifi_ChooseAPFromWFC(&picked);
    printf("    assert wifi_step([HeardAp { saved: true, last_network: true, dbm: %di32, "
           "strikes: %uu32, failed_at: %uu32 }", dbm, strikes, wifi_bad[0].at);
    if (second)
        printf(", HeardAp { saved: %s, last_network: %s, dbm: -45i32, strikes: 0u32, failed_at: 0u32 }",
               boolean(*second != 'x'), boolean(*second == 'a'));
    printf("], %uu32, %uu32, true, false, false) == ", sim_time(), laps);
    if (profile < 0) puts(".Wait");
    else printf(".Try(%d)\n", picked.bssid[5] - 1);
}

// Use the same simulated clock and BSSID as the driver. The simulated
// connection has no address here, so a previously up link counts as lost.
static void compare_attempt(unsigned previous, unsigned elapsed, int held, bool refused) {
    forget_all();
    wifi_bad[0].strikes = previous;
    wifi_bad[0].bssid[5] = WifiData->curAp.bssid[5] = 1;
    wifi_trying = true;
    wifi_was_up = held >= 0;
    wifi_tried_at = sim_time() - elapsed;
    if (wifi_was_up) wifi_up_at = sim_time() - held;
    WifiData->curMode = refused ? WIFIMODE_CANNOTCONNECT : WIFIMODE_NORMAL;
    wifi_judge();
    printf("    assert wifi_strikes(%uu32, %uu32, ", previous, elapsed);
    if (held < 0) printf(".None");
    else printf(".Some(%du32)", held);
    printf(", %s, false) == %uu32\n", boolean(refused), wifi_bad[0].strikes);
}

void compare_choices(void) {
    WifiData->reqFlags = WFLAG_REQ_DSI_MODE;
    WifiData->curMode = WIFIMODE_SCAN;
    WifiData->wfc_number_of_configs = 2;
    for (int i = 0; i < 2; i++) {
        WifiData->wfc[i].ssid_len = 1;
        WifiData->wfc[i].ssid[0] = 'a' + i;
        WifiData->aplist[i].flags = WFLAG_APDATA_ACTIVE;
        WifiData->aplist[i].ssid_len = 1;
        WifiData->aplist[i].ssid[0] = 'a';
        WifiData->aplist[i].bssid[5] = i + 1;
        WifiData->aplist[i].rssi = -45;
    }

    puts("namespace nds\ntest \"the Blood scan agrees with DSWifi\" {");
    compare_scan(0, -40, 0, 0, NULL);
    compare_scan(1, -60, 0, 0, NULL);
    compare_scan(3, -61, 0, 0, NULL);
    compare_scan(4, -61, 0, 0, NULL);
    compare_scan(4, -45, 0, 0, "a"); // tie
    compare_scan(4, -70, 0, 0, "a"); // stronger on the same network
    compare_scan(4, -70, 0, 0, "b"); // stronger on another saved network
    compare_scan(4, -70, 0, 0, "x"); // not saved
    const unsigned wait[] = { 0, 0, 2, 4, 8, 15 };
    const unsigned avoid[] = { 0, 0, 30, 60, 120, 300 };
    compare_scan(4, -30, 1, 0, "a");
    for (int n = 2; n <= 5; n++) {
        compare_scan(4, -30, n, wait[n] - 1, NULL);
        compare_scan(4, -30, n, wait[n], NULL);
        compare_scan(4, -30, n, avoid[n] - 1, "a");
        compare_scan(4, -30, n, avoid[n], "a");
    }
    compare_attempt(0, 2, -1, true);
    compare_attempt(1, 2, -1, true);
    compare_attempt(0, 3, -1, true);
    compare_attempt(2, 4, -1, false);
    compare_attempt(4, 5, -1, false);
    compare_attempt(2, 63, 59, false);
    compare_attempt(2, 64, 60, false);
    puts("}");
}
