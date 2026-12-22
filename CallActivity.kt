private fun startWifiCall() {
    val key = ByteArray(32) { index -> (index + 1).toByte() }
    VoiceCallService.start(
        context = this,
        localPort = 45000,
        peerIp = "192.168.1.50",
        peerPort = 45000,
        sessionKey32 = key
    )
    key.fill(0)
}

private fun endWifiCall() {
    VoiceCallService.stop(this)
}
