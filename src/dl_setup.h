#pragma once
// ============================================================================
//  Datalogger framework internals: h4setup() and HTTPClient()
//  Auto-relocated verbatim from the old monolithic main.cpp. Included ONLY by
//  datalogger.h (one translation unit). Beginners never need to open this.
// ============================================================================

void h4setup(){
  // Heap on entry, i.e. after H4 has started and H4P_ConfigService has loaded the
  // stored globals from LittleFS but before anything here runs. Compare against
  // the figure printed at the end of init to see what setup itself costs: this
  // build has little headroom and H4AsyncTCP refuses connections when free heap
  // drops below H4AT_HEAP_THROTTLE_LO + _heap_alloc.
  Serial.printf("Free heap at setup: %u bytes (largest block %u)\n",
                (unsigned)heap_free_now(), (unsigned)heap_max_block_now());

  // Bind each sensor object to its multiplexer channel, build the channel union,
  // and size calibration storage. Must run before any sensor use / header build.
  bind_sensors();

  // Show info on WIFI
  Serial.print(wifitype);
#if !H4P_USE_WIFI_AP
  Serial.print(F(" connecting to ")); Serial.println(WIFI_SSID);
#else
  Serial.println(F(" connecting")); 
#endif

#if USE_MQTT
	h4p[brokerTag()]=MQTT_SERVER;
	for (int i=0;i<BIG_SIZE;i++) {
		big[i]=i;
	}
#endif

#if H4P_SECURE
#if USE_HTTPREQ && SECURE_HTTPREQ
	auto testRootCA = reinterpret_cast<const uint8_t*>(const_cast<char*>(test_root_ca.c_str()));
	h4ah.secureTLS(testRootCA, test_root_ca.length() + 1);
	Serial.printf("HTTP CERT Validation: %s\n", H4AsyncClient::isCertValid(testRootCA, test_root_ca.length() + 1) ? "SUCCEEDED" : "Failed");
#endif // SECURE_HTTPREQ

#if USE_MQTT && SECURE_MQTT
	auto mqCert = reinterpret_cast<const uint8_t*>(const_cast<char*>(MQTT_CERT.c_str()));
	Serial.printf("MQTT CERT Validation: %s\n", H4AsyncClient::isCertValid(mqCert,MQTT_CERT.length()+1) ? "SUCCEEDED" : "Failed");
	h4mqtt.secureTLS(mqCert, MQTT_CERT.length()+1);
#endif // USE_MQTT

#if SECURE_WEBSERVER
	Serial.printf("WEBSERVER CERT Validation: %s\n", H4AsyncClient::isCertValid((const uint8_t*)WEBSERVER_CERT.c_str(), WEBSERVER_CERT.length() + 1) ? "SUCCEEDED" : "Failed");
	Serial.printf("WEBSERVER KEY Validation: %s\n", H4AsyncClient::isPrivKeyValid((const uint8_t*)WEBSERVER_PRIV_KEY.c_str(), WEBSERVER_PRIV_KEY.length() + 1) ? "SUCCEEDED" : "Failed");
	h4wifi.hookWebserver([](){
		h4wifi.secureTLS((const uint8_t*)WEBSERVER_PRIV_KEY.c_str(), WEBSERVER_PRIV_KEY.length() + 1, 
							NULL, 0,
						(const uint8_t*)WEBSERVER_CERT.c_str(), WEBSERVER_CERT.length() + 1);
		h4wifi.useSecurePort();
	});
#endif // SECURE_WEBSERVER

#endif // H4P_SECURE

  // HTTP basic authentication, in station mode only.
  //
  // On a shared network anyone routable can reach the dashboard, so the password
  // matters. In access-point mode it does not: getting far enough to make a
  // request already means knowing the WPA2 hotspot password. What it does cost
  // there is real - an extra 401 round-trip on a whole separate socket for every
  // page load, against an lwIP built with MEMP_NUM_TCP_PCB 5 - and Android opens
  // captive portals in a restricted webview that handles basic-auth prompts
  // badly, so the sign-in page would often just fail to appear.
#if !H4P_USE_WIFI_AP
	h4wifi.authenticate(DATALOGGER_UI_USER, DATALOGGER_UI_PASSWORD);
#endif

  // Register the SPA and the JSON API. This has to go through hookWebserver
  // rather than run here: H4P_WiFi::_startWebserver() destroys every handler
  // and rebuilds them on each WiFi transition, so routes registered once at
  // setup would disappear the first time the device switched between AP and
  // station mode.
  h4wifi.hookWebserver(dl_register_api);

#if USE_MQTT
	h4.every(300, []()
			 {
#if defined(ARDUINO_ARCH_ESP32)
				Serial.printf("H=%u M=%u m=%u S=%u\n", _HAL_freeHeap(MALLOC_CAP_INTERNAL), _HAL_maxHeapBlock(MALLOC_CAP_INTERNAL), _HAL_minHeapBlock(MALLOC_CAP_INTERNAL), uxTaskGetStackHighWaterMark(NULL));
#else
				Serial.printf("H=%u M=%u m=%u\n", _HAL_freeHeap(), _HAL_maxHeapBlock(), _HAL_minHeapBlock());
#endif
				h4p["heap"] = _HAL_freeHeap();
				h4p["pool"] = mbx::pool.size();
				});
#endif

  Serial.println("Starting v" WS_VERSION);   // space required: C++11 would
                                             // otherwise read "v"WS_VERSION as a
                                             // user-defined literal suffix
  boot_ms = millis();
#if defined(ARDUINO_ARCH_ESP8266)
  boot_id = ESP.getChipId() ^ micros();
  sanitize_csv_text(ESP.getResetReason(), reset_reason_buf, sizeof(reset_reason_buf));
#else
  boot_id = micros();
  // This used to be the literal string "unknown", which threw away the one fact
  // that separates a collapsing rail from a firmware crash. Every CSV row and
  // every debug line said "unknown" through an entire boot-loop investigation
  // conducted by guesswork as a direct result.
  {
    const char* why;
    switch (esp_reset_reason()) {
      case ESP_RST_POWERON:  why = "poweron";  break;  // rail came up cleanly
      case ESP_RST_BROWNOUT: why = "brownout"; break;  // supply collapsed: THE one to look for
      case ESP_RST_PANIC:    why = "panic";    break;  // crash - there is a backtrace to find
      case ESP_RST_TASK_WDT: why = "task_wdt"; break;
      case ESP_RST_INT_WDT:  why = "int_wdt";  break;
      case ESP_RST_WDT:      why = "wdt";      break;
      case ESP_RST_SW:       why = "sw";       break;  // h4/reboot and esptool
      case ESP_RST_DEEPSLEEP:why = "deepsleep";break;
      case ESP_RST_EXT:      why = "ext";      break;  // EN pin
      default:               why = "unknown";  break;
    }
    sanitize_csv_text(String(why), reset_reason_buf, sizeof(reset_reason_buf));
  }
#endif
  RtcRestartRecord rtc_record;
  rtc_time_valid = read_rtc_restart_record(rtc_record);
  if (rtc_time_valid) {
    rtc_boot_epoch = rtc_record.epoch;
    strncpy(boot_time_source_buf, "waiting", sizeof(boot_time_source_buf) - 1);
    boot_time_source_buf[sizeof(boot_time_source_buf) - 1] = '\0';
  }

  Serial.println(F(""));
  Serial.println(F("Initialisation:"));

  // The calibration command set. This is the ONLY calibration interface: the
  // web UI reaches exactly these commands over /rest/<command>/<params>, so
  // anything possible in the browser is possible over a serial cable, and vice
  // versa. "cal" and "set" only work between cal_start and cal_stop.
  h4p.addCmd("cal", 0, 0, cal_cmd);
  h4p.addCmd("set", 0, 0, cal_set_cmd);
  h4p.addCmd("show_cal", 0, 0, cal_show_cmd);
  h4p.addCmd("cal_start", 0, 0, cal_start_cmd);
  h4p.addCmd("cal_stop", 0, 0, cal_stop_cmd);
  h4p.addCmd("cal_discard", 0, 0, cal_discard_cmd);
  h4p.addCmd("cal_reset", 0, 0, cal_reset_cmd);
  h4p.addCmd("cal_select", 0, 0, cal_select_cmd);
  // Machine-readable ('@' line) counterparts for tools/calibrator
  h4p.addCmd("calinfo", 0, 0, calinfo_cmd);
  h4p.addCmd("caljson", 0, 0, caljson_cmd);
  h4p.addCmd("calstat", 0, 0, calstat_cmd);
  h4p.addCmd("calavg", 0, 0, calavg_cmd);
  h4p.addCmd("calput", 0, 0, cal_put_cmd);
  // Start the clock by hand so the logger can record before it has a GPS fix.
  h4p.addCmd("settime", 0, 0, settime_cmd);
  // Radio state and how much of the time the CPU rests (dl_power.h).
  h4p.addCmd("power", 0, 0, power_cmd);
#if DL_BOARD_COSIME
  h4p.addCmd("setwake", 0, 0, setwake_cmd);
  h4p.addCmd("poweroff", 0, 0, poweroff_cmd);
  h4p.addCmd("gpsnow", 0, 0, gpsnow_cmd);
  h4p.addCmd("gpsevery", 0, 0, gpsevery_cmd);
  h4p.addCmd("setlog", 0, 0, setlog_cmd);
  h4p.addCmd("warmup", 0, 0, warmup_cmd);
  h4p.addCmd("sleep", 0, 0, sleep_cmd);
#if DL_DEBUG_LOG
  h4p.addCmd("dbgdump", 0, 0, dbgdump_cmd);
  h4p.addCmd("dbgclear", 0, 0, dbgclear_cmd);
  h4p.addCmd("dumpfile", 0, 0, dumpfile_cmd);
  h4p.addCmd("rtcregs", 0, 0, rtcregs_cmd);
#endif
#endif

  // Non-i2c devices
#if RUN_TEST
  Serial.print(F("- TEST:                     "));
  Serial.println(test.init() ? F("Success") : F("Failed"));
#endif

  // SPI devices
#if USE_MICROSD
Serial.print(F("- MicroSD:                  "));
  dl_spi_begin();               // COSIME names its SPI pins; the 8266 uses defaults
  if(! sd.init(DL_PIN_SD_CS)){
    Serial.println(F("Failed (SD card missing)"));
  } else {
    Serial.println(F("Success"));
    // Latch these for the status page as well as printing them. They used to be
    // filled in only after a successful data write, but writing is gated on a
    // valid GPS time - so a logger still waiting for a fix reported "-1 MB" for
    // both, which reads as a broken card rather than "not measured yet". We are
    // already paying for the SPI walk here, so keep the answer.
    dl_sd_cap_mb  = sd.getCapacityMB();
    dl_sd_free_mb = sd.getFreeMB();
    Serial.print("  Storage capacity:      "); Serial.print(dl_sd_cap_mb, 2); Serial.println(" MB");
    Serial.print("  Free storage capacity: "); Serial.print(dl_sd_free_mb, 2); Serial.println(" MB");
  }
#endif

  // Analogue devices
#if USE_BATTERY
  Serial.print(F("- Battery:                  "));
  dl_adc_begin();               // 11 dB attenuation on COSIME: 4.2 V cell = 2.1 V at the pin
  dl_ext_power_begin();         // charger power-good input, COSIME only
  bat.configure(DL_PIN_BATT, DL_BATT_DIVIDER, DL_BATT_ABSENT_MV);
  Serial.println(bat.init() ? F("Success") : F("Failed (Battery not detected)"));
#endif

  // A slave left mid-transaction by a previous reset holds the bus down and stays
  // that way across reboots, because the ESP resets but its sensors do not. Clear
  // it before probing anything, so this recovers by itself rather than needing
  //
  // The mux address pins must be driven BEFORE the first bus access: on COSIME the
  // TCA9548A address is GPIO-selected, so probing 0x70 before setting them is
  // probing an address we have not chosen yet.
  dl_mux_address_begin();
  // somebody to walk to the logger and pull the power.
  dl_wire_begin();
  i2c_bus_ok = dl_i2c_bus_reset();
  Serial.print(F("- I2C bus:                  "));
  Serial.println(i2c_bus_ok
    ? F("Ready")
    : F("STUCK (SCL held low - power-cycle the logger)"));

  // Battery-backed clock. Probed here, after the bus is up but before any
  // multiplexer channel is selected: the DS3231 sits on the MAIN bus next to the
  // TCA9548A, so this is the one point in the sequence where the bus is
  // unambiguously pointed at it.
  //
  // This is what makes COSIME able to start logging on its own. Without it the
  // board has no clock that survives a reboot, so it sits at "Waiting for first
  // fresh/sane GPS date/time" until someone types settime - and with no GPS
  // fitted, forever.
#if DL_BOARD_COSIME
  Serial.print(F("- DS3231 clock:             "));
  ds3231_present = i2c_bus_ok && rtc.init();
  if (!i2c_bus_ok) {
    Serial.println(F("Skipped (bus stuck)"));
  } else if (!ds3231_present) {
    Serial.println(F("Failed (not fitted?)"));
  } else {
    uint32_t rtc_epoch = 0;
    if (rtc.read(rtc_epoch) && is_rtc_epoch_sane(rtc_epoch)) {
      rtc_time_valid = true;
      rtc_boot_epoch = rtc_epoch;
      // "waiting", not the source name: the GPS still gets its grace period to
      // produce something better. activate_rtc_boot_time() stamps the real
      // source if and when the fallback actually fires.
      strncpy(boot_time_source_buf, "waiting", sizeof(boot_time_source_buf) - 1);
      boot_time_source_buf[sizeof(boot_time_source_buf) - 1] = '\0';
      char when[24];
      format_utc_timestamp(rtc_epoch, when, sizeof(when));
      Serial.printf("Success (%s UTC)\n", when);
    } else if (rtc.lost_power()) {
      // The chip is fine, its oscillator stopped - no coin cell, or a flat one.
      Serial.println(F("Success (clock never set - needs settime or GPS)"));
    } else {
      Serial.println(F("Success (time out of range - needs settime or GPS)"));
    }

    // Wake cause. A1F set means the alarm woke us, clear means SW2 did.
    //
    // A1F is deliberately NOT cleared here, and that is a change from how this
    // started. A1F holds SQW low, and SQW is one of the two parallel pull-downs
    // holding the rail up - so leaving it set means an alarm wake is held by BOTH
    // SQW and TURN_OFF for the whole wake, instead of by TURN_OFF alone from ~2 s
    // after boot onwards. Clearing it here threw away a hold for no benefit, and
    // did so at the one moment the board is least able to survive losing it.
    //
    // Make the pin work before reasoning about what it is doing. On a chip that
    // has just powered up, A1IE is 0 (alarm not connected to INT/SQW) and BBSQW
    // is 0 (pin goes high impedance the moment VCC drops) - so SQW idles high
    // forever and the alarm can neither hold the rail nor restore it. This used
    // to be set only inside arm_alarm(), i.e. only at power-off, which left the
    // pin dead for the whole wake and dead again after any RTC reset.
    //
    // Must come BEFORE the stale-A1F check below: that check clears A1F to
    // release SQW, which means nothing while A1IE still leaves the pin
    // disconnected from the alarm in the first place.
    if (!rtc.configure_output()) {
      Serial.println(F("  ! DS3231 control register write failed - SQW will not work"));
    }

    // The clear now happens in dl_power_off(), where releasing SQW is the point -
    // EXCEPT for a stale flag, which has to be cleared here.
    //
    // A1F is battery-backed, so one left standing from a previous cycle pulls SQW
    // low the instant power is applied: the rail comes up on its own, before any
    // firmware runs, and then SQW holds the board on for the whole wake. That is
    // the "it turns on by itself when I connect power" behaviour.
    //
    // A1F alone cannot tell that from a real wake - it is the same bit. The alarm
    // TIME can: a genuine wake boots a second or two after its alarm, while a
    // stale flag is minutes or days past. So keep the flag (and the second hold
    // on the rail) only when the alarm is recent; otherwise clear it, which drops
    // SQW and leaves TURN_OFF as the sole hold, exactly as on an SW2 wake.
    //
    // Without a trusted clock the flag is LEFT ALONE. That is the opposite of
    // what this first did, and the reversal was paid for: treating an undatable
    // flag as stale and clearing it produced a boot loop - roughly thirty boots,
    // each about two seconds long, every one logged rtc=present-but-unset. A1F
    // can be the only thing holding the rail, and releasing a hold you cannot
    // reason about drops the board mid-boot, over and over.
    //
    // Staying on is recoverable - pull the power, or set the clock and let the
    // next power-off clear the flag properly. A rail that collapses two seconds
    // into every boot is not: it cannot even be reflashed.
    woke_on_alarm = rtc.alarm_fired();
    if (woke_on_alarm) {
      uint32_t now_epoch = 0, alarm_epoch = 0;
      if (rtc.read(now_epoch) && rtc.read_alarm(alarm_epoch)) {
        // The clock is trustworthy, so TURN_OFF - asserted by initVariant() long
        // before this line - is a hold we can rely on. Release SQW now, whether
        // the flag was a real wake or one left standing.
        //
        // Holding A1F for the whole wake did give the rail two independent holds,
        // but it also meant SQW read LOW for essentially the entire time the board
        // was powered, which makes the signal almost impossible to interpret with
        // a meter: low no longer distinguished "the alarm just fired" from "the
        // board is simply awake". Now low means one thing - the wake itself.
        //
        // The recency test still decides the wake CAUSE, it just no longer decides
        // whether to clear.
        woke_on_alarm = (int32_t)(now_epoch - alarm_epoch) >= 0
                     && (now_epoch - alarm_epoch) <= DL_ALARM_RECENT_S;
        rtc.clear_alarm_flag();
      } else {
        // No trusted clock: leave the flag ALONE. Clearing an undatable flag cost
        // a thirty-boot loop once already - A1F can be the only thing holding the
        // rail, and releasing a hold that cannot be reasoned about drops the board
        // mid-boot, repeatedly. Staying on is recoverable; that was not.
        Serial.println(F("  ! DS3231 has no trusted time - keeping the alarm flag set"));
      }
    }
    Serial.print(F("- Wake cause:               "));
    Serial.println(woke_on_alarm ? F("DS3231 alarm") : F("button or power-on"));
  }
#if USE_GPS
  // Does this wake hunt for a fix? Decided once, here, as soon as the clock is
  // known - and before the probe, because a wake with no window due leaves the
  // receiver unpowered and never touches it. That is what keeps the GPS from
  // costing every five-second wake a second or more of listening, or a ten-second
  // sweep when nothing is fitted.
  gps_due = dl_gps_window_due(rtc_time_valid ? rtc_boot_epoch : 0, &gps_due_why);
  if (gps_due) dl_gps_power_on();
#endif
#endif

  // i2c multiplexer
#if I2C_MULTI
  Serial.print(F("- i2c multiplexer           "));
  if(! i2c_bus_ok){
    Serial.println(F("Skipped (bus stuck)"));
  } else if(! mp.init()){
    Serial.println(F("Failed"));
  } else {
    Serial.println(F("Success"));
  }
#endif

  // PWR_SW1 was asserted in initVariant() and is never released - see the comment
  // there. An earlier version dropped it whenever no GPS answered, which sounded
  // thrifty and was the one state that can hang the main I2C bus: the low-side
  // FET opens the GPS's ground while +3V3 and the bus pull-ups stay connected, so
  // the part back-powers instead of switching off.
#if USE_GPS
#if DL_BOARD_COSIME
  // UART GPS on J11 (or the Qwiic one on J12 in a DL_GPS_UART=0 build). The
  // UART one is not on the I2C bus, so a stuck bus is irrelevant to it.
  Serial.print(DL_GPS_UART ? F("  - u-blox GPS (UART):      ")
                           : F("  - XA1110 GPS:             "));
  if (gps_due) {
    dl_gps_probe(gps_boot_note, sizeof(gps_boot_note));
    Serial.println(gps_boot_note);
  } else {
    Serial.printf("Off - no window due (%s)\n", gps_due_why);
  }
#else
  Serial.print(F("  - XA1110 GPS:             "));
  gps_present = i2c_bus_ok && gps.init();
  Serial.println(!i2c_bus_ok ? F("Skipped (bus stuck)")
                            : gps_present ? F("Success") : F("Failed (not fitted?)"));
  dl_i2c_apply_limits();   // SparkFun_I2C_GPS calls Wire.begin(): resets the limit
#endif
#endif

// Creates the list of everything that can be calibrated
#if USE_BME280
  quantities.push_back("temperature"); // Add to the quantities list
  quantities.push_back("h2o"); // Add to the quantities list
  quantities.push_back("pressure"); // Add to the quantities list
#endif
#if USE_SCD30
  quantities.push_back("co2"); // Add to the quantities list
#endif
#if USE_SEN0465
  quantities.push_back("o2"); // Add to the quantities list
#endif
#if USE_CAL
  // Bind the calibration value store now that the quantity list is complete, and
  // load /cal.dat. Must happen before anything reads a calibration. Values live
  // in a fixed array rather than H4's globals map: the map cost ~120 bytes an
  // entry and a fully calibrated logger has 60 of them, which is most of the
  // heap the access point needs. Also migrates anything an older firmware left
  // in the globals, once.
  cal.storage_begin(quantities, numSensors);
  cal.on_clock(dl_now_epoch);   // every point is stored with its date
  dl_calbk_begin();       // restores it from the SD card if it was wiped
#endif

  // Initialise each sensor instance (type-major, one line per bus it sits on).
#if USE_BME280
  for (size_t i = 0; i < BME_COUNT; ++i) {
    Serial.printf("  - BME280 sensor (bus %u):    ", (unsigned)bme_buses[i]);
    Serial.println(!i2c_bus_ok ? F("Skipped (bus stuck)")
                               : bme_sensors[i]->init() ? F("Success") : F("Failed"));
  }
#endif

#if USE_SCD30
  for (size_t i = 0; i < SCD_COUNT; ++i) {
    Serial.printf("  - SCD-30 sensor (bus %u):    ", (unsigned)scd_buses[i]);
    if(!i2c_bus_ok){ Serial.println(F("Skipped (bus stuck)")); continue; }
    Serial.println(scd_sensors[i]->init() ? F("Success") : F("Failed"));
    scd_sensors[i]->enable_self_calibration(false); // don't calibrate, we want to do that manually
    scd_sensors[i]->set_interval(2);                // minimum every 2s
#if USE_BME280
    // Start measuring with the air pressure already set. It used to be sent only
    // with every third sample, so the first ones read several percent low - and a
    // logger that powers down between samples never got past the first.
    for (size_t b = 0; b < BME_COUNT; ++b)
      if (bme_buses[b] == scd_buses[i]) scd_sensors[i]->set_air_pressure(bme_sensors[b]->airP());
#endif
  }
#endif

#if USE_SEN0465
#if DL_BOARD_COSIME
  // Retry until every instance answers or the bound expires, whichever is first.
  // One shared loop, so the worst case is a single timeout for the whole set
  // rather than one per absent channel. Report the elapsed time: the bound above
  // should be set from what this actually prints, not from a guess.
  {
    // Per instance, not per group. An unpopulated channel keeps the shared loop
    // running to the full timeout, so a group figure would report the timeout for
    // every sensor and hide the one number this exists to measure: how long the
    // fitted part actually takes to answer. That number sets both this bound and
    // the always-on threshold, so it has to be the real one.
    uint32_t probe_t0 = millis();
    uint32_t ready_ms[SEN_COUNT];
    for (size_t i = 0; i < SEN_COUNT; ++i) ready_ms[i] = 0;
    if (i2c_bus_ok) {
      for (;;) {
        bool all_present = true;
        for (size_t i = 0; i < SEN_COUNT; ++i) {
          if (sen_sensors[i]->is_present()) continue;
          if (sen_sensors[i]->init()) ready_ms[i] = millis() - probe_t0;
          else                        all_present = false;
        }
        if (all_present || (millis() - probe_t0) >= SEN_BOOT_PROBE_TIMEOUT_MS) break;
        delay(SEN_BOOT_PROBE_INTERVAL_MS);
      }
    }
    for (size_t i = 0; i < SEN_COUNT; ++i) {
      Serial.printf("  - SEN0465 sensor (bus %u):   ", (unsigned)sen_buses[i]);
      if (!i2c_bus_ok)                       Serial.println(F("Skipped (bus stuck)"));
      else if (sen_sensors[i]->is_present()) Serial.printf("Success (answered after %lu ms)\n",
                                               (unsigned long)ready_ms[i]);
      else                                   Serial.printf("Failed (gave up after %lu ms)\n",
                                               (unsigned long)SEN_BOOT_PROBE_TIMEOUT_MS);
    }
  }
#else
  for (size_t i = 0; i < SEN_COUNT; ++i) {
    Serial.printf("  - SEN0465 sensor (bus %u):   ", (unsigned)sen_buses[i]);
    Serial.println(!i2c_bus_ok ? F("Skipped (bus stuck)")
                               : sen_sensors[i]->init() ? F("Success") : F("Failed"));
  }
#endif
#endif

#if USE_ADS1115
  for (size_t i = 0; i < ADS_COUNT; ++i) {
    Serial.printf("  - ADS1115 (bus %u):          ", (unsigned)ads_buses[i]);
    Serial.println(!i2c_bus_ok ? F("Skipped (bus stuck)")
                               : ads_sensors[i]->init() ? F("Success") : F("Failed"));
  }
#endif

#if USE_MLX90614
  for (size_t i = 0; i < MLX_COUNT; ++i) {
    Serial.printf("  - MLX90614 sensor (bus %u):  ", (unsigned)mlx_buses[i]);
    Serial.println(!i2c_bus_ok ? F("Skipped (bus stuck)")
                               : mlx_sensors[i]->init() ? F("Success") : F("Failed"));
  }
#endif

  // Several drivers call Wire.begin() from their own init(), which resets the
  // clock-stretch limit to the 150 ms core default. Re-apply it now that the last
  // one has run, otherwise the bound is never actually in force at runtime.
  dl_i2c_apply_limits();

  Serial.println(F("Initialisation completed"));
  Serial.println(F(""));

  // In AP mode localIP() is the (unused) station address and prints as
  // "(IP unset)", which reads like a failure. Report the address clients will
  // actually use.
  WiFiMode_t wm = WiFi.getMode();
  Serial.print(F("IP address: "));
  Serial.println((wm == WIFI_AP || wm == WIFI_AP_STA) ? WiFi.softAPIP() : WiFi.localIP());
  // This build runs close to the heap floor; H4AsyncTCP stops accepting
  // connections below ~13 KB. Worth seeing on every boot report.
  Serial.printf("Free heap: %u bytes (largest block %u)\n",
                (unsigned)heap_free_now(), (unsigned)heap_max_block_now());

  build_data_header();

#if USE_GPS
  // Drain the GPS FIFO in bounded slices. This keeps Wi-Fi, the web UI and the
  // sensor sampler responsive even when the GPS delivers a burst of NMEA data.
  // Only poll a GPS that answered. Otherwise re-probe slowly instead: a unit whose
  // GPS is slow to power up, or plugged in later, still gets found, without paying
  // an absent-device I2C timeout four times a second in the meantime.
#if DL_BOARD_COSIME
  // Windowed rather than continuous, and opened further down - after safe mode
  // has been decided, which this point in the boot is too early to know. No slow
  // re-probe either: the window schedule (dl_gps_schedule_apply) is the re-probe,
  // once per interval instead of once a minute.
#else
  // Drain the GPS FIFO in bounded slices. This keeps Wi-Fi, the web UI and the
  // sensor sampler responsive even when the GPS delivers a burst of NMEA data.
  auto gps_start_polling = [](){
    if (gps_poll_timer) return;
    gps_poll_timer = h4.every(GPS_POLL_INTERVAL_MS, [](){
      if (gps_quarantine_active) return;
      uint32_t chars = gps.update_values(GPS_SLICE_MAX_MS, GPS_SLICE_MAX_CHARS);
      gps_chars_since_sample += chars;
      if (gps.pollTimedOut()) gps_poll_timeout_count++;
    });
  };

  // Safe mode skips the GPS window for the same reason it skips the AP: after
  // repeated short boots, do less, not more.
  if (gps_present && !DL_IN_SAFE_MODE) {
    gps_start_polling();
  } else {
    // Re-probe only. The supply is not touched: PWR_SW1 stays asserted for the
    // life of the board, so a GPS plugged in later is already grounded and simply
    // starts answering.
    gps_probe_timer = h4.every(GPS_REPROBE_MS, [gps_start_polling](){
      if (!gps.init()) return;
      gps_present = true;
      dl_notify("GPS appeared - starting polling");
      if (gps_probe_timer) { h4.cancel(gps_probe_timer); gps_probe_timer = nullptr; }
      gps_start_polling();
    });
  }
#endif
#endif

#if DL_BOARD_COSIME
  // --- User LED and the WiFi button ----------------------------------------
  //
  // The AP does not come up on its own: h4wifi.apManual was set before H4
  // started, so the radio stays off until somebody asks for it. That is what a
  // battery logger wants, and it is only safe to cycle the AP at all because the
  // captive-portal DNS is now a raw lwIP responder - the old AsyncUDP path
  // deadlocked the tcpip thread on exactly this start/stop route.
  dl_led_update();

  // H4 owns the debouncing, as asked. The pin object filters the bounce; we
  // sample its already-debounced logical level and do the click classification,
  // because H4Plugins has no multi-click primitive.
  dl_btn = new h4pDebounced(DL_PIN_BUTTON, INPUT, ACTIVE_LOW, DL_BTN_DEBOUNCE_MS);
  h4.every(20, [](){ dl_button_poll(); });

  // Drop the AP again once nobody has been connected for a while.
  h4.every(5000, [](){
    // Setup mode ends the moment the logger can actually log. gps_boot_locked is
    // exactly that, and it is set by settime_cmd, by a sane GPS fix and by
    // activate_rtc_boot_time() - all three ways in, without hooking each.
    if (dl_setup_mode && gps_boot_locked) {
      dl_setup_mode = false;
      // Restart the idle clock rather than inheriting however long the AP has
      // already been up: whoever just set the time is mid-session, and cutting
      // them off seconds later would be a poor reward for fixing it.
      dl_wifi_last_station_ms = millis();
      dl_notify("Clock set - leaving setup mode");
    }
#if USE_GPS
    // A board whose whole purpose right now is to acquire a time should keep
    // asking. One window gives up after DL_GPS_WINDOW_MAX_MS.
    // gps_seen, not gps_present: the receiver is switched off between windows,
    // and re-asking for one that never answered would sweep every 5 s.
    if (dl_setup_mode && !DL_IN_SAFE_MODE && gps_seen && !gps_window_open) dl_gps_request("setup");
#endif
    if (!h4wifi.apIsUp()) return;
    // Never time the AP out during setup. Two minutes is easily missed by
    // somebody walking back to a bench, and an access point that vanishes with
    // no explanation is the worst possible failure for a mode that exists to be
    // reachable.
    if (dl_setup_mode) { dl_wifi_last_station_ms = millis(); return; }
    if (WiFi.softAPgetStationNum() > 0) { dl_wifi_last_station_ms = millis(); return; }
    if ((uint32_t)(millis() - dl_wifi_last_station_ms) >= DL_WIFI_IDLE_MS) {
      dl_notify("No clients - switching WiFi off");
      dl_wifi_set(false);
    }
  });
#endif

  // --- TEMPORARY: access-point heartbeat -----------------------------------
  // Diagnostic for "the phone sees the hotspot but never gets an IP address".
  // The station count is the discriminator: if it never reaches 1 the phone is
  // not associating at all (beacon, channel or WPA2 handshake); if it reaches 1
  // and drops back with no lease, association works and the DHCP exchange is
  // what is failing, which on this board points at heap. Remove once the AP is
  // known good - it costs a print every 2 s.
  h4.every(2000, [](){
    WiFiMode_t m = WiFi.getMode();
    if(m != WIFI_AP && m != WIFI_AP_STA) return;
    // H4AsyncServer::checkMemory() refuses a connection - and lwIP then sends RST,
    // which is what a browser calls "the connection was reset" - unless free heap
    // exceeds H4AT_HEAP_THROTTLE_LO + _heap_alloc AND the largest block exceeds
    // H4AT_HEAP_THROTTLE_LO + _block_alloc. Print both margins so it is obvious
    // from the log whether the gate is the problem.
    // MUST track _heap_alloc in H4P_WiFi::_startWebserver(). This has now been
    // wrong twice - printed 2100 when the gate was 4600, then 3200 when the gate
    // was 2200-or-3800-depending-on-open-connections - and each time I read the
    // log as evidence and drew the wrong conclusion from it. A duplicated
    // constant in a diagnostic is worse than no diagnostic.
    const uint32_t need_heap  = H4AT_HEAP_THROTTLE_LO + 1600; // + _heap_alloc
    const uint32_t need_block = H4AT_HEAP_THROTTLE_LO;        // + _block_alloc(0)
    uint32_t heap  = heap_free_now();
    uint32_t block = heap_max_block_now();
    // q and mbx are the two things that can grow without bound and take the heap
    // with them. q is H4's task queue - every h4.once()/h4.every() is an entry,
    // and the OOM backtraces point straight at H4::add(), so a queue that climbs
    // means timers are being created faster than they retire. mbx is
    // H4AsyncTCP's buffer pool; that one climbing means connections are not
    // giving their buffers back. A crash at 8488 bytes free on a 365-byte
    // request says the collapse happens between two of these lines, so the trend
    // matters more than any single reading.
    //
    // oc/uc (live H4AsyncClient objects) and act/tw (lwIP's own pcb lists) were
    // here too while the memory faults were being tracked down. Both are gone
    // now that they have answered their questions: oc/uc showed connection
    // objects were NOT accumulating, and act/tw showed TIME_WAIT was not eating
    // the heap either. Add them back the same way if the trail ever goes cold
    // again - lwIP's lists need <lwip/priv/tcp_priv.h>, walked with
    // "for(struct tcp_pcb* p=tcp_tw_pcbs; p; p=p->next)".
    Serial.printf("[ap] mode=%s ip=%s stations=%u heap=%u/%u block=%u/%u q=%u mbx=%u %s\n",
                  (m == WIFI_AP) ? "AP" : "AP_STA",
                  WiFi.softAPIP().toString().c_str(),
                  (unsigned)WiFi.softAPgetStationNum(),
                  (unsigned)heap, (unsigned)need_heap,
                  (unsigned)block, (unsigned)need_block,
                  (unsigned)h4.size(), (unsigned)mbx::pool.size(),
                  (heap >= need_heap && block >= need_block) ? "accepting" : "REFUSING");

    // Self-heal a station interface the scan could not put away.
    //
    // WiFi.mode(WIFI_AP) needs heap to tear the station down, so it is most
    // likely to fail exactly when a sweep has just spent the heap - and when it
    // fails, the station it left up is what keeps the heap too low to try
    // again. One capture sat in AP_STA for 43 consecutive heartbeats with free
    // heap pinned at 2272 and every accept refused, because the one restore
    // attempt happened at the worst possible moment and nothing ever retried.
    //
    // This costs one comparison per beat and only acts when the radio is in a
    // state it should not be resting in. h4pWiFiScanRestoreAP() declines while a
    // sweep is actually using the station, so this cannot interrupt a scan.
    if(m == WIFI_AP_STA && !h4pWiFiScanRestoreAP()){
      // The restore failed, which means WiFi.mode(WIFI_AP) could not get the
      // heap it needs to tear the station down - and the station it could not
      // remove is exactly what is holding the heap down. Retrying the same call
      // every beat cannot break that; one capture sat at heap=1768 block=576
      // printing SCAN MODE RESTORE FAILED while refusing 27 accepts in a row.
      //
      // Idle connections are the only memory here we own outright, at roughly
      // 1.5 KB apiece. Give them up: the client's page is already dead in this
      // state (every request is being refused), so nothing is lost that was not
      // lost already, and the next beat gets a real chance to put the radio
      // back. This is recovery from a state that should no longer be reachable
      // now that the scan start floors price in enableSTA - it is the net under
      // that fix, not a substitute for it.
      auto conns = H4AsyncClient::openConnections;   // copy: close() mutates it
      for(auto c : conns) if(c) c->close();
      if(conns.size())
        Serial.printf("[ap] restore stuck in AP_STA - released %u connection(s)\n",
                      (unsigned)conns.size());
    }
  });

  // How long a calibration step averages (calavg), on every board
  {
    uint32_t avg = h4_gvExists(DL_GV_CAL_AVG) ? (uint32_t)h4_gvGetInt(DL_GV_CAL_AVG)
                                              : DL_CAL_AVG_DEFAULT_S;
    cal_avg_s = (avg < DL_CAL_AVG_MIN_S || avg > DL_CAL_AVG_MAX_S) ? DL_CAL_AVG_DEFAULT_S : avg;
  }

  // Set up regular measurements
#if DL_BOARD_COSIME
  // Runtime-settable on COSIME; MEASUREMENT_INTERVAL remains the default, so a
  // board that has never been configured samples exactly as it always did.
  {
    uint32_t secs = h4_gvExists(DL_GV_LOG_SECS) ? (uint32_t)h4_gvGetInt(DL_GV_LOG_SECS)
                                                : (uint32_t)MEASUREMENT_INTERVAL;
    if (secs < 1 || secs > 86400) secs = MEASUREMENT_INTERVAL;
    // Before the interval: it decides whether that interval leaves time to sleep.
    uint32_t warm = h4_gvExists(DL_GV_WARMUP) ? (uint32_t)h4_gvGetInt(DL_GV_WARMUP) : DL_WARMUP_DEFAULT_S;
    warmup_s = warm < DL_WARMUP_MIN_S || warm > DL_WARMUP_MAX_S ? DL_WARMUP_DEFAULT_S : warm;
    dl_log_interval_apply(secs);
  }
  dl_gps_schedule_apply(h4_gvExists(DL_GV_GPS_HOURS) ? (uint32_t)h4_gvGetInt(DL_GV_GPS_HOURS)
                                                     : DL_GPS_HOURS_DEFAULT);

  // Duty cycling, last: everything it checks before dropping the rail has to
  // exist first. Off unless explicitly persisted on.
  duty_sleep_enabled = h4_gvExists(DL_GV_SLEEP) && h4_gvGetInt(DL_GV_SLEEP) != 0;
  Serial.print(F("- Duty cycling:             "));
  Serial.println(duty_sleep_enabled ? F("on") : F("off (staying awake)"));

  // One line per wake, written before anything else can go wrong. This is the
  // record the battery test is actually run for: each occurrence proves the
  // board came back, and "wake=alarm" proves the DS3231 did it rather than a
  // finger on the button. The uptime column restarting is the power cut itself.
  // Raw RTC state goes in the line too. A board that is looping cannot be watched
  // over a console - the whole reason dbg.csv exists - so the evidence has to be
  // recorded as it happens. ctrl/stat show whether SQW is configured and whether
  // the oscillator stopped; the ALARM1 bytes, compared against what was last
  // armed, say whether VBAT held the battery-backed registers at all.
  uint8_t ctl = 0, sta = 0, rt[7] = {0}, a1[4] = {0};
  if (ds3231_present) { rtc.read_registers(ctl, sta); rtc.read_raw(rt, a1); }
  dl_dbg("BOOT reset=%s wake=%s rtc=%s duty=%s log=%lus batt=%s ctrl=%02X stat=%02X a1=%02X%02X%02X%02X",
         reset_reason_buf,
         woke_on_alarm ? "alarm" : "button/power-on",
         ds3231_present ? (rtc.lost_power() ? "present-but-unset" : "ok") : "absent",
         duty_sleep_enabled ? "on" : "off",
         (unsigned long)log_interval_s,
         bat.is_battery_present() ? "present" : "absent",
         ctl, sta, a1[0], a1[1], a1[2], a1[3]);
#if USE_GPS
  // Only on wakes that hunt. A "not due" line on every five-minute wake would
  // bury the one a day that matters.
  if (gps_due) dl_dbg("GPS due (%s): %s", gps_due_why, gps_boot_note);
#endif

  // The one power configuration that cannot work, said once rather than left to
  // be rediscovered: this charger feeds the system load from its input and relies
  // on the cell to buffer transients, so with no cell a radio burst collapses the
  // rail. The firmware already knows both halves - say so.
  if (dl_ext_power() == DL_PWR_PRESENT && !bat.is_battery_present()) {
    Serial.println(F("  ! External power with NO battery fitted - the charger cannot"));
    Serial.println(F("    buffer load transients; expect brownouts under radio bursts"));
  }

  // First boot / set device. A button or power-on wake means somebody is
  // plausibly standing here; no clock off the DS3231 means they cannot be told
  // anything useful and the board cannot log or sleep. Bring the radio up by
  // itself so the clock can be set from a phone. An ALARM wake is excluded
  // deliberately - nobody is there, and the board is already awake in this
  // state, so the radio would just double the drain waiting for no one.
  //
  // The GPS half of this needs no code: with no clock a window is always due
  // (dl_gps_window_due), so a fitted receiver starts hunting just below and
  // disciplines the DS3231 the moment it has a position fix.
  if (!woke_on_alarm && !rtc_time_valid) {
    dl_setup_mode = true;
    // Count consecutive short boots on this path only. If the last few boots all
    // died within DL_SHORT_BOOT_S, raising the radio again just repeats whatever
    // killed them - so stop, stay up, and say why. The count is cleared by a boot
    // that survives, so a healthy board never sees this.
    int shorts = h4_gvExists(DL_GV_SHORT_BOOTS) ? h4_gvGetInt(DL_GV_SHORT_BOOTS) : 0;
    if (shorts >= DL_SHORT_BOOT_LIMIT) {
      dl_safe_mode = true;
      Serial.printf("- SAFE MODE:                %d short boots in a row - not starting WiFi\n", shorts);
      Serial.println(F("    Set the clock over USB, or fix the supply, then power-cycle."));
    } else {
      h4_gvSetInt(DL_GV_SHORT_BOOTS, shorts + 1, true);
    }
    // Either way, a boot that lives long enough is proof the trouble has passed.
    h4.once(DL_SHORT_BOOT_S * 1000UL, [](){
      if (h4_gvExists(DL_GV_SHORT_BOOTS) && h4_gvGetInt(DL_GV_SHORT_BOOTS) != 0)
        h4_gvSetInt(DL_GV_SHORT_BOOTS, 0, true);
    });
  }
  if (dl_setup_mode && !dl_safe_mode) {
    Serial.println(F("- Setup wake:               no clock set - WiFi on so you can set it"));
    // Raised from a timer, NOT inline. Every path that has ever brought the AP up
    // successfully has done so from the H4 loop - the button handler does - and
    // h4setup() runs before H4's WiFi service has finished starting. Calling
    // apUp() from here left the board silent on the console, which is a poor
    // trade for saving one second.
    h4.once(DL_SETUP_WIFI_DELAY_MS, [](){ dl_wifi_set(true); });
  }

#if USE_GPS
  // Before dl_duty_arm(), so the window is already holding the board when the
  // first sleep attempt is made.
  if (gps_due) {
    if (gps_present && !dl_safe_mode) {
      dl_gps_window_open(gps_due_why);
    } else {
      // Due but nothing answered (or safe mode): count it as this interval's
      // attempt, so an absent receiver costs one probe per interval rather than
      // one per wake, and cut its power.
      if (!gps_present) dl_gps_mark_tried();
      dl_gps_power_off();
    }
  }
#endif

  dl_duty_arm();
#else
  h4.every(MEASUREMENT_INTERVAL * 1000, processData);
#endif

  // Calibration coefficients are worked out from the stored points on every
  // lookup (Cal::get_calibration_coefficients). Nothing derived is stored: a
  // minute timer used to write derived points here, which then looked measured.
  #if USE_CAL

  // Latch the Calibration tab's live reading here rather than inside the HTTP
  // handler that reports it. measure_gas() blocks on I2C, and on a
  // single-threaded device that stalled ACK processing for every open
  // connection each time the page polled. 2 s is well inside the 10 s poll, so
  // the number on screen is no staler than it was, and the bus is now read at a
  // fixed rate instead of once per client per poll. Does nothing at all until a
  // sensor is selected on the Calibration tab.
  h4.every(2000, [](){ dl_cal_live_update(); });
  #endif

  // Here, not with the commands above: the seconds spent probing sensors and the
  // GPS would otherwise count as a busy CPU.
  dl_power_begin();

  // One scan after boot, so the WiFi tab is never empty on a fresh device.
  //
  // Timing is the whole trick. NOT from here directly: at this point in setup()
  // the access point does not exist yet - the device is still in WIFI_STA with a
  // deliberately-doomed WiFi.begin() in flight, and the AP only comes up later,
  // asynchronously, when that connect fails. Scanning in that window is exactly
  // what the H4HARDEN:ap_no_background_scan note in H4P_WiFiAP.cpp records as
  // having caused a crash loop: the scan is aborted by the AP's own mode change,
  // and its disconnect events feed back into the path trying to start the AP.
  //
  // So wait for the AP to be genuinely up AND for nobody to have connected. In
  // that window the largest free block measures ~6960 - six times what a scan
  // needs - versus ~1136 once a browser is on the page. Runs once, then stops.
  // REMOVED: the boot scan.
  //
  // It worked exactly as designed - "[scan] boot scan, heap=7112 block=6544"
  // followed by "SCAN COMPLETE: 4 network(s)", on every boot - and it still had
  // to go, because a scan permanently costs ~640 bytes of heap that never comes
  // back (recorded at H4P_WiFi.cpp:645). Spending that before the user has even
  // connected meant every page load afterwards started poorer.
  //
  // Measured consequence: a five-reboot crash loop in four minutes. Boot, scan,
  // phone connects, page transfer starts at heap 920 / block 488, "[tx] out of
  // memory queueing 485 bytes - closing", OOM, reboot, scan again. The device
  // paid for a network list on every restart and then could not serve the page
  // that would have displayed it.
  //
  // Pressing Search still scans, which is what the user actually asked for; it
  // just no longer happens unasked at the worst possible moment.
}

/*
void publishDevice(const std::string &topic, const std::string &payload){
	Serial.printf("Publishing %s to %s\n", CSTR(payload), CSTR(topic));
#if USE_MQTT
	h4mqtt.publishDevice(topic, payload, 1);
#endif
}

void publishDevice(const std::string &topic, long long payload){
	publishDevice(topic, stringFromInt(payload, "%lu"));
}
*/
#if USE_HTTPREQ
void HTTPClient() {
#if SECURE_HTTPREQ
	h4ah.GET("https://www.howsmyssl.com/a/check", [](ARMA_HTTP_REPLY reply){
#else
	h4ah.GET("http://jsonplaceholder.typicode.com/todos/1", [](ARMA_HTTP_REPLY reply){
#endif
		auto rCode = reply.httpResponseCode;
		auto response = reply.asJsonstring();
		auto headers = reply.responseHeaders;
		Serial.printf("code %d response %s\n", rCode, response.c_str());

		for (auto &h:headers) {
			Serial.printf("%s : %s\n", h.first.c_str(), h.second.c_str());
		}
		headers.clear();
		publishDevice("response", response);
	});
}
#endif

