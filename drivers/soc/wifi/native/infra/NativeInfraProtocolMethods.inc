// SPDX-License-Identifier: BSD-2-Clause-Patent
  IOReturn getCHANNEL(apple80211_channel_data *reply) override
  { return erhai_sta_channels::channel(reply, piano_wifi_assoc_snapshot); }
  IOReturn getPOWERSAVE(apple80211_powersave_data*) override { return kIOReturnUnsupported; }
  IOReturn getTXPOWER(apple80211_txpower_data*) override { return kIOReturnUnsupported; }
  IOReturn getRATE(apple80211_rate_data *reply) override
  { return erhai_sta_link::rate(reply, piano_wifi_assoc_snapshot); }
  IOReturn getOP_MODE(apple80211_opmode_data *reply) override
  {
    using namespace erhai_sta_request_observation;
    return observeRead(counters.opMode, [&] { return readStationOpMode(reply); });
  }
  static IOReturn readStationOpMode(apple80211_opmode_data *reply)
  {
    using namespace piano_sta_provider;
    if (!reply) return kIOReturnBadArgument;
    Scalar answer{};
    if (Station(piano_wifi_assoc_snapshot).getOpMode(answer) != Status::Success) return kIOReturnNotReady;
    *reply = {answer.version, answer.value};
    return kIOReturnSuccess;
  }
  IOReturn getRSSI(apple80211_rssi_data *reply) override
  { return erhai_sta_link::rssi(reply, piano_wifi_assoc_snapshot); }
  IOReturn getSUPPORTED_CHANNELS(apple80211_sup_channel_data *reply) override
  { return erhai_sta_channels::supported(reply); }
  IOReturn getGUARD_INTERVAL(apple80211_guard_interval_data*) override { return kIOReturnUnsupported; }
  IOReturn getMCS(apple80211_mcs_data*) override { return kIOReturnUnsupported; }
  IOReturn getPOWER_DEBUG_INFO(apple80211_power_debug_info*) override { return kIOReturnUnsupported; }
  IOReturn getHT_CAPABILITY(apple80211_ht_capability *out) override
  {
    piano_sta_provider::Power power;
    const bool up = piano_sta_provider::Station(piano_wifi_assoc_snapshot).getPower(power) ==
                    piano_sta_provider::Status::Success;
    return erhai_sta_awdl_caps::fillHtCapability(out, up) ? kIOReturnSuccess : (out ? kIOReturnNotReady : kIOReturnBadArgument);
  }
  IOReturn getMCS_VHT(apple80211_mcs_vht_data*) override { return kIOReturnUnsupported; }
  IOReturn getCHANNELS_INFO(apple80211_channels_info *reply) override
  { return erhai_sta_link::channelsInfo(reply); }
  IOReturn getVHT_CAPABILITY(apple80211_vht_capability *out) override
  {
    piano_sta_provider::Power power;
    const bool up = piano_sta_provider::Station(piano_wifi_assoc_snapshot).getPower(power) ==
                    piano_sta_provider::Status::Success;
    return erhai_sta_awdl_caps::fillVhtCapability(out, up) ? kIOReturnSuccess : (out ? kIOReturnNotReady : kIOReturnBadArgument);
  }
  IOReturn getROAM_PROFILE(apple80211_roam_profile_all_bands*) override { return kIOReturnUnsupported; }
  IOReturn getCHIP_COUNTER_STATS(apple80211_chip_stats*) override { return kIOReturnUnsupported; }
  IOReturn getDBG_GUARD_TIME_PARAMS(apple80211_dbg_guard_time_params*) override { return kIOReturnUnsupported; }
  IOReturn getLEAKY_AP_STATS_MODE(apple80211_leaky_ap_setting*) override { return kIOReturnUnsupported; }
  IOReturn getCOUNTRY_CHANNELS(apple80211_country_channel_data*) override { return kIOReturnUnsupported; }
  IOReturn getPRIVATE_MAC(apple80211_private_mac_data*) override { return kIOReturnUnsupported; }
  IOReturn getRANGING_ENABLE(apple80211_ranging_enable_request_t*) override { return kIOReturnUnsupported; }
  IOReturn getRANGING_START(apple80211_ranging_start_request_t*) override { return kIOReturnUnsupported; }
  IOReturn getAWDL_RSDB_CAPS(apple80211_rsdb_capability*) override { return kIOReturnUnsupported; }
  IOReturn getTKO_PARAMS(apple80211_tko_params*) override { return kIOReturnUnsupported; }
  IOReturn getTKO_DUMP(apple80211_tko_dump*) override { return kIOReturnUnsupported; }
  IOReturn getHW_SUPPORTED_CHANNELS(apple80211_sup_channel_data*) override { return kIOReturnUnsupported; }
  IOReturn getBTCOEX_PROFILE(apple80211_btcoex_profile*) override { return kIOReturnUnsupported; }
  IOReturn getBTCOEX_PROFILE_ACTIVE(apple80211_btcoex_profile_active_data*) override { return kIOReturnUnsupported; }
  IOReturn getTRAP_INFO(apple80211_trap_info_data*) override { return kIOReturnUnsupported; }
  IOReturn getTHERMAL_INDEX(apple80211_thermal_index_t*) override { return kIOReturnUnsupported; }
  IOReturn getMAX_NSS_FOR_AP(apple80211_btcoex_max_nss_for_ap_data*) override { return kIOReturnUnsupported; }
  IOReturn getBTCOEX_2G_CHAIN_DISABLE(apple80211_btcoex_2g_chain_disable*) override { return kIOReturnUnsupported; }
  IOReturn getPOWER_BUDGET(apple80211_power_budget_t*) override { return kIOReturnUnsupported; }
  IOReturn getOFFLOAD_TCPKA_ENABLE(apple80211_offload_tcpka_enable_t*) override { return kIOReturnUnsupported; }
  IOReturn getRANGING_CAPS(apple80211_ranging_capabilities_t*) override { return kIOReturnUnsupported; }
  IOReturn getLQM_CONFIG(apple80211_lqm_config_t*) override { return kIOReturnUnsupported; }
  IOReturn getTRAP_CRASHTRACER_MINI_DUMP(apple80211_trap_mini_dump_data*) override { return kIOReturnUnsupported; }
  IOReturn getBEACON_INFO(apple80211_beacon_info_t *reply) override
  { return handleBeaconInfo(reply); }
  IOReturn getCHIP_POWER_RANGE(apple80211_chip_power_limit*) override { return kIOReturnUnsupported; }
  IOReturn getNSS(apple80211_nss_data *reply) override
  { return erhai_sta_link::nss(reply, piano_wifi_assoc_snapshot); }
  IOReturn getHW_ADDR(apple80211_hw_mac_address *reply) override
  { return erhai_sta_driver_available::answerHwAddr(driverAvail_, reply, station_.bytes); }
  IOReturn getCHIP_DIAGS(appl80211_chip_diags_data*) override { return kIOReturnUnsupported; }
  IOReturn getHP2P_CTRL(apple80211_hp2p_ctrl*) override { return kIOReturnUnsupported; }
  IOReturn getBSS_BLACKLIST(bss_blacklist*) override { return kIOReturnUnsupported; }
  IOReturn getTXRX_CHAIN_INFO(apple80211_txrx_chain_info*) override { return kIOReturnUnsupported; }
  IOReturn getMIMO_STATUS(apple80211_mimo_status*) override { return kIOReturnUnsupported; }
  IOReturn getCUR_PMK(apple80211_pmk*) override { return kIOReturnUnsupported; }
  IOReturn getDYNSAR_DETAIL(apple80211_dynsar_detail*) override { return kIOReturnUnsupported; }
  IOReturn getCOUNTRY_CHANNELS_INFO(apple80211_channels_info*) override { return kIOReturnUnsupported; }
  IOReturn getLQM_SUMMARY(apple80211_lqm_summary*) override { return kIOReturnUnsupported; }
  IOReturn getSLOW_WIFI_FEATURE_ENABLED(apple80211_slow_wifi_feature_enabled*) override { return kIOReturnUnsupported; }
  IOReturn getTIMESYNC_INFO(apple80211_timesync_info*) override { return kIOReturnUnsupported; }
  IOReturn getSENSING_CONFIG(apple80211_sensing_config_t*) override { return kIOReturnUnsupported; }
  IOReturn getSENSING_DATA(apple80211_sensing_data_t*) override { return kIOReturnUnsupported; }
  IOReturn getWCL_FW_HOT_CHANNELS(apple80211_fw_hot_channels*) override { return kIOReturnUnsupported; }
  IOReturn getWCL_BSS_INFO(apple80211_beacon_msg *reply) override
  { return handleWclBssInfo(reply); }
  IOReturn getWCL_TRAFFIC_COUNTERS(apple80211_wcl_traffic_counters *reply) override
  { return handleWclTrafficCounters(reply); }
  IOReturn getWCL_GET_TX_BLANKING_STATUS(unsigned int*) override { return kIOReturnUnsupported; }
  IOReturn getHE_COUNTERS(apple80211_he_counters_ctl*) override { return kIOReturnUnsupported; }
  IOReturn getWCL_CHANNELS_INFO(apple80211ChannelInfo *reply) override
  { return erhai_sta_driver_available::answerWclChannelsInfo(driverAvail_, reply); }
  IOReturn getRSN_XE(apple80211_rsn_xe_data*) override { return kIOReturnUnsupported; }
  IOReturn getSIB_COEX_STATUS(apple80211_sib_coex_status *out) override
  {
    return erhai_sta_awdl_caps::fillSibCoexStatus(out) ? kIOReturnSuccess : kIOReturnBadArgument;
  }
  IOReturn getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *reply) override
  { return handleWclExtendedBssInfo(reply); }
  IOReturn getWCL_LOW_LATENCY_INFO_STATS(apple80211_wcl_low_latency_stats*) override { return kIOReturnUnsupported; }
  IOReturn getWCL_BGSCAN_CACHE_RESULT(apple80211_bgscan_cached_network_data_list*) override { return kIOReturnUnsupported; }
  IOReturn getWCL_WNM_OFFLOAD(apple80211_wcl_wnm_offload_t*) override { return kIOReturnUnsupported; }
  IOReturn getWIFI_NOISE_PER_ANT(apple80211_noise_per_ant_t*) override { return kIOReturnUnsupported; }
  IOReturn getFW_CLOCK_INFO(apple80211_fw_clock_info*) override { return kIOReturnUnsupported; }
  IOReturn getTIMESYNC_STATS(apple80211_timesync_stats*) override { return kIOReturnUnsupported; }
  IOReturn getSYSTEM_SLEEP_CONFIG(apple80211_system_sleep_config*) override { return kIOReturnUnsupported; }
  IOReturn getSMARTCCA_OPMODE(apple80211_smartcca_opmode*) override { return kIOReturnUnsupported; }
  IOReturn getLQM_STATISTICS(apple80211_lqm_statistics *reply) override
  { return handleLqmStatistics(reply); }
  IOReturn getHE_CAPABILITY(apple80211_he_capability*) override { return kIOReturnUnsupported; }
  IOReturn getDEVICE_ORIENTATION(apple80211_device_orientation*) override { return kIOReturnUnsupported; }
  IOReturn getACCESSORY_STATE(apple80211_device_accessory_info*) override { return kIOReturnUnsupported; }
  IOReturn getP2P_DEVICE_CAPABILITY(apple80211_p2p_device_capability*) override { return kIOReturnUnsupported; }
  IOReturn getPOWERTABLE_VERSION(apple80211_powertable_version_data*) override { return kIOReturnUnsupported; }
  IOReturn getMCS_HE(apple80211_mcs_he_data*) override { return kIOReturnUnsupported; }
  IOReturn getMCS_BE(apple80211_mcs_be_data*) override { return kIOReturnUnsupported; }
  IOReturn getROAM_SLEEP_HISTORY(apple80211_roam_sleep_history*) override { return kIOReturnUnsupported; }
  IOReturn getSENSING_GET_INFO(apple80211_sensing_info_t*) override { return kIOReturnUnsupported; }
  IOReturn getCSI_FIRMWARE_STATS(apple80211_firmware_csi_stats_t*) override { return kIOReturnUnsupported; }
  IOReturn setCIPHER_KEY(apple80211_key *key) override
  { return handleCipherKey(key); }
  IOReturn setCHANNEL(apple80211_channel_data*) override { return kIOReturnUnsupported; }
  IOReturn setPOWERSAVE(apple80211_powersave_data*) override { return kIOReturnUnsupported; }
  IOReturn setTXPOWER(apple80211_txpower_data*) override { return kIOReturnUnsupported; }
  IOReturn setRATE(apple80211_rate_data*) override { return kIOReturnUnsupported; }
  IOReturn setIBSS_MODE(apple80211_network_data*) override { return kIOReturnUnsupported; }
  IOReturn setAP_MODE(apple80211_apmode_data*) override { return kIOReturnUnsupported; }
  IOReturn setIE(apple80211_ie_data*) override { return kIOReturnUnsupported; }
  IOReturn setWOW_TEST(apple80211_wow_test_data*) override { return kIOReturnUnsupported; }
  IOReturn setCLEAR_PMKSA_CACHE(void*) override { return kIOReturnUnsupported; }
  IOReturn setVIRTUAL_IF_CREATE(apple80211_virt_if_create_data *request) override
  { return handleAwdlCreate(request); }
  IOReturn setHT_CAPABILITY(apple80211_ht_capability*) override { return kIOReturnUnsupported; }
  IOReturn setOFFLOAD_ARP(apple80211_offload_arp_data *) override
  { return handleWclAuxSet(); }
  IOReturn setOFFLOAD_NDP(apple80211_offload_ndp_data*) override { return kIOReturnUnsupported; }
  IOReturn setGAS_REQ(apple80211_gas_query_t*) override { return kIOReturnUnsupported; }
  IOReturn setVHT_CAPABILITY(apple80211_vht_capability*) override { return kIOReturnUnsupported; }
  IOReturn setROAM_PROFILE(apple80211_roam_profile_all_bands*) override { return kIOReturnUnsupported; }
  IOReturn setDBG_GUARD_TIME_PARAMS(apple80211_dbg_guard_time_params*) override { return kIOReturnUnsupported; }
  IOReturn setLEAKY_AP_STATS_MODE(apple80211_leaky_ap_setting*) override { return kIOReturnUnsupported; }
  IOReturn setPRIVATE_MAC(apple80211_private_mac_data*) override { return kIOReturnUnsupported; }
  IOReturn setRESET_CHIP(apple80211_reset_command*) override { return kIOReturnUnsupported; }
  IOReturn setCRASH(apple80211_crash_command*) override { return kIOReturnUnsupported; }
  IOReturn setRANGING_ENABLE(apple80211_ranging_enable_request_t*) override { return kIOReturnUnsupported; }
  IOReturn setRANGING_START(apple80211_ranging_start_request_t*) override { return kIOReturnUnsupported; }
  IOReturn setRANGING_AUTHENTICATE(apple80211_ranging_authenticate_request_t*) override { return kIOReturnUnsupported; }
  IOReturn setTKO_PARAMS(apple80211_tko_params*) override { return kIOReturnUnsupported; }
  IOReturn setBTCOEX_PROFILE(apple80211_btcoex_profile*) override { return kIOReturnUnsupported; }
  IOReturn setBTCOEX_PROFILE_ACTIVE(apple80211_btcoex_profile_active_data*) override { return kIOReturnUnsupported; }
  IOReturn setTHERMAL_INDEX(apple80211_thermal_index_t*) override { return kIOReturnUnsupported; }
  IOReturn setBTCOEX_2G_CHAIN_DISABLE(apple80211_btcoex_2g_chain_disable*) override { return kIOReturnUnsupported; }
  IOReturn setPOWER_BUDGET(apple80211_power_budget_t*) override { return kIOReturnUnsupported; }
  IOReturn setOFFLOAD_TCPKA_ENABLE(apple80211_offload_tcpka_enable_t*) override { return kIOReturnUnsupported; }
  IOReturn setLQM_CONFIG(apple80211_lqm_config_t*) override { return kIOReturnUnsupported; }
  IOReturn setDYNAMIC_RSSI_WINDOW_CONFIG(apple80211_dynamic_rssi_window_config*) override { return kIOReturnUnsupported; }
  IOReturn setUSB_HOST_NOTIFICATION(apple80211_usb_host_notification_data*) override { return kIOReturnUnsupported; }
  IOReturn setHP2P_CTRL(apple80211_hp2p_ctrl*) override { return kIOReturnUnsupported; }
  IOReturn setBSS_BLACKLIST(bss_blacklist *) override
  { return handleBssBlacklist(); }
  IOReturn setSET_PROPERTY(apple80211_set_property_unserialized_data*) override { return kIOReturnUnsupported; }
  IOReturn setROAM_CACHE_UPDATE(apple80211_roam_cache_data*) override { return kIOReturnUnsupported; }
  IOReturn setPM_MODE(apple80211_pm_mode *) override
  { return handleWclAuxSet(); }
  IOReturn setREALTIME_QOS_MSCS(apple80211_state_data*) override { return kIOReturnUnsupported; }
  IOReturn setSENSING_CONFIG(apple80211_sensing_config_t*) override { return kIOReturnUnsupported; }
  IOReturn setSENSING_ENABLE(apple80211_sensing_enable_t*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_LEAVE_NETWORK(apple80211_leave_network *) override
  { return handleWclLeaveNetwork(); }
  IOReturn setWCL_REASSOC(apple80211_reassoc*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_SET_ROAM_LOCK(apple80211_set_roam_lock *) override
  { return handleWclAuxSet(); }
  IOReturn setWCL_LEGACY_ROAM_PROFILE_CONFIG(apple80211_legacy_roam_profile_config *) override
  { return handleWclAuxSet(); }
  IOReturn setWCL_ROAM_PROFILE_CONFIG(apple80211_roam_profile_config *) override
  { return handleWclAuxSet(); }
  IOReturn setWCL_ROAM_USER_CACHE(apple80211_user_roam_cache*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_SCAN_ABORT(void *) override
  { return erhai_sta_scan::abort(this); }
  IOReturn setWCL_REAL_TIME_MODE(apple80211_wcl_real_time_mode *) override
  { return handleWclAuxSet(); }
  IOReturn setWCL_ARP_MODE(apple80211_wcl_arp_mode *) override
  { return handleWclAuxSet(); }
  IOReturn setWCL_JOIN_ABORT(apple80211_wcl_abort_join *) override
  { return handleWclJoinAbort(); }
  IOReturn setWCL_TRIGGER_CC(triggerCC*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_SCAN_REQ(apple80211ScanRequest *) override
  { return erhai_sta_scan::schedule(this); }
  IOReturn setWCL_ASSOCIATE(apple80211AssocCandidates *req) override
  { return handleWclAssociate(req); }
  IOReturn setWCL_QOS_PARAMS(apple80211_wcl_qos_params *) override
  { return handleWclAuxSet(); }
  IOReturn setWCL_LINK_UP_DONE(void *) override
  { return handleWclLinkUpDone(); }
  IOReturn setWCL_SET_SCAN_HOME_AWAY_TIME(scanHomeAndAwayTime *) override
  { return handleWclAuxSet(); }
  IOReturn setVOICE_IND_STATE(apple80211_voice_ind_state*) override { return kIOReturnUnsupported; }
  IOReturn setRSN_XE(apple80211_rsn_xe_data*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_ACCESSORY_POWER_LIMIT_WIFI_ENH(apple80211_mws_accessory_power_limit*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_ULOFDMA_STATE(apple80211_wcl_ulofdma_state*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_ACTION_FRAME(apple80211_wcl_action_frame*) override { return kIOReturnUnsupported; }
  IOReturn setGAS_ABORT(void*) override { return kIOReturnUnsupported; }
  IOReturn setOS_FEATURE_FLAGS(apple80211_feature_flags*) override { return kIOReturnUnsupported; }
  IOReturn setDHCP_RENEWAL_DATA(apple80211_dhcp_renewal_data*) override { return kIOReturnUnsupported; }
  IOReturn setBATTERY_POWERSAVE_CONFIG(apple80211_battery_ps_config*) override { return kIOReturnUnsupported; }
  IOReturn setMIMO_CONFIG(apple80211_mimo_config*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_CONFIG_BG_MOTIONPROFILE(apple80211_bg_motion_profile*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_CONFIG_BG_NETWORK(apple80211_bg_network*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_CONFIG_BGSCAN(apple80211_bg_scan*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_CONFIG_BG_PARAMS(apple80211_bg_params *) override
  { return handleWclAuxSet(); }
  IOReturn setPOWER_PROFILE(apple80211_power_profile*) override { return kIOReturnUnsupported; }
  IOReturn setHEARTBEAT(void*) override { return kIOReturnUnsupported; }
  IOReturn setINTERFACE_SETTING(apple80211_interface_setting*) override { return kIOReturnUnsupported; }
  IOReturn setBYPASS_TX_POWER_CAP(apple80211_bypass_tx_power_cap*) override { return kIOReturnUnsupported; }
  IOReturn setFACETIME_WIFICALLING_PARAMS(apple80211_facetime_wificalling_params*) override { return kIOReturnUnsupported; }
  IOReturn setIPV4_PARAMS(apple80211_ipv4_params *) override
  { return handleWclAuxSet(); }
  IOReturn setWCL_WNM_OPS(apple80211_wcl_wnm_config_t*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_WNM_OFFLOAD(apple80211_wcl_wnm_offload_t*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_LIMITED_AGGREGATION(apple80211_limited_aggregation_config*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_BCN_MUTE_CONFIG(apple80211_bcn_mute_config*) override { return kIOReturnUnsupported; }
  IOReturn setEAP_FILTER_CONFIG(apple80211_eap_filter_config*) override { return kIOReturnUnsupported; }
  IOReturn setWOW_LOW_POWER_MODE(apple80211_wow_low_power_mode*) override { return kIOReturnUnsupported; }
  IOReturn setDUAL_POWER_MODE(apple80211_dual_power_mode_params*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_UPDATE_FAST_LANE(apple80211_fastlane *) override
  { return handleWclAuxSet(); }
  IOReturn setVIRTUAL_IF_STATE(apple80211_virtual_if_state *arg) override
  { return erhai_sta_awdl_probe::observeVifState(awdlProbe_, arg); }
  IOReturn setWCL_ASSOCIATED_SLEEP(apple80211_associated_sleep_config *) override
  { return handleWclAuxSet(); }
  IOReturn setCONGESTION_CTRL_IND(apple80211_congestion_control_indication*) override { return kIOReturnUnsupported; }
  IOReturn setSTAND_ALONE_MODE_STATE(apple80211_standalone_state*) override { return kIOReturnUnsupported; }
  IOReturn setIPV6_PARAMS(apple80211_ipv6_params*) override { return kIOReturnUnsupported; }
  IOReturn setINFRA_ENUMERATED(apple80211_infra_enumerated *) override
  {
    erhai_sta_driver_available::onInfraEnumerated(this, bsdLoop_, driverAvail_);
    return kIOReturnUnsupported;
  }
  IOReturn setLMTPC_CONFIG(apple80211_lmtpc_config*) override { return kIOReturnUnsupported; }
  IOReturn setTRAFFIC_ENG_PARAMS(apple80211_traffic_eng_params*) override { return kIOReturnUnsupported; }
  IOReturn setLE_SCAN_PARAM(apple80211_le_scan_params*) override { return kIOReturnUnsupported; }
  IOReturn setTIMESYNC_GPIO(apple80211_timesync_gpio*) override { return kIOReturnUnsupported; }
  IOReturn setHOST_CLOCK_INFO(apple80211_host_clock_info*) override { return kIOReturnUnsupported; }
  IOReturn setFW_CLOCK_SOURCE(apple80211_fw_clock_source*) override { return kIOReturnUnsupported; }
  IOReturn setTIMESYNC_TX_POLICY(apple80211_timesync_tx_policy*) override { return kIOReturnUnsupported; }
  IOReturn setTIMESYNC_RX_POLICY(apple80211_timesync_rx_policy*) override { return kIOReturnUnsupported; }
  IOReturn setTIMESTAMPING_EN(apple80211_timestamping_en*) override { return kIOReturnUnsupported; }
  IOReturn setWCL_SOI_CONFIG(appl80211_sleep_on_inactivity_config*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_TIME_SHARING_WIFI_ENH(apple80211_mws_time_sharing*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_WIFI_TYPE_7_BITMAP_WIFI_ENH(apple80211_mws_wifi_channel_bitmap*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_COEX_BITMAP_WIFI_ENH(apple80211_mws_wifi_channel_bitmap*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_DISABLE_OCL_BITMAP_WIFI_ENH(apple80211_mws_wifi_channel_bitmap*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_RFEM_CONFIG_WIFI_ENH(apple80211_mws_rfem_config*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_ASSOC_PROTECTION_BITMAP_WIFI_ENH(apple80211_mws_wifi_channel_bitmap*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_SCAN_FREQ_WIFI_ENH(apple80211_mws_scan_freq*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_SCAN_FREQ_MODE_WIFI_ENH(apple80211_mws_scan_freq_mode*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_CONDITION_ID_BITMAP_WIFI_ENH(apple80211_mws_condition_id_config*) override { return kIOReturnUnsupported; }
  IOReturn setMWS_ANTENNA_SELECTION_WIFI_ENH(apple80211_mws_antenna_selection*) override { return kIOReturnUnsupported; }
  IOReturn setNDD_REQ(apple80211_ndd_data*) override { return kIOReturnUnsupported; }
  IOReturn setDBRG_ENTROPY(apple80211_drbg_entropy*) override { return kIOReturnUnsupported; }
  IOReturn setSDB_ENABLE(apple80211_sdb_enable*) override { return kIOReturnUnsupported; }
  IOReturn setBTCOEX_EXT_PROFILE(apple80211_btcoex_ext_profile*) override { return kIOReturnUnsupported; }
  IOReturn setDEVICE_ORIENTATION(apple80211_device_orientation*) override { return kIOReturnUnsupported; }
  IOReturn setACCESSORY_STATE(apple80211_device_accessory_info*) override { return kIOReturnUnsupported; }
  IOReturn setOS_ELIGIBILITY(apple80211_os_eligibility*) override { return kIOReturnUnsupported; }
  IOReturn setTX_MODE_CONFIG(apple80211_tx_mode_config*) override { return kIOReturnUnsupported; }
  IOReturn setELNA_POWER_GAIN(apple80211_elna_power_gain*) override { return kIOReturnUnsupported; }
  IOReturn setBW_CHANGE(apple80211_bw_change*) override { return kIOReturnUnsupported; }
  IOReturn setRC2_BT_COEX_PARAM(apple80211_rc2_bt_coex_param*) override { return kIOReturnUnsupported; }
