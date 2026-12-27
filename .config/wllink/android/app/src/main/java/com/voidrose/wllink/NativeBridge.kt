package com.voidrose.wllink

import java.nio.ByteBuffer

object NativeBridge {
    init {
        System.loadLibrary("wllink_jni")
        nativeInit()
    }

    const val DEFAULT_PORT = 51820

    /* Channels (must match shared/proto.h) */
    const val CH_CONTROL = 0x01
    const val CH_INPUT = 0x02
    const val CH_CLIPBOARD = 0x03
    const val CH_FILE = 0x04
    const val CH_AUDIO_UP = 0x05
    const val CH_AUDIO_DOWN = 0x06
    const val CH_VIDEO_UP = 0x07

    /* Control ops */
    const val CTRL_PING = 0x01
    const val CTRL_PONG = 0x02
    const val CTRL_HELLO = 0x03
    const val CTRL_STREAM_CMD = 0x04
    const val CTRL_CAM_PLI = 0x05
    const val CTRL_UDP_BIND = 0x06
    const val CTRL_NOTIFY = 0x07
    const val CTRL_DISCONNECT = 0x08
    const val CTRL_UNPAIR = 0x09
    const val CTRL_CAM_CFG = 0x0A

    /* Streams */
    const val STREAM_MIC = 1
    const val STREAM_AUDIO_RELAY = 2
    const val STREAM_CAM = 3

    /* Input ops */
    const val IN_PTR_MOVE = 0x01
    const val IN_PTR_BTN = 0x02
    const val IN_PTR_SCROLL = 0x03
    const val IN_KEY_EVDEV = 0x04
    const val IN_KEY_UTF8 = 0x05
    const val IN_WS_STEP = 0x06

    /* Linux input button/key codes */
    const val BTN_LEFT = 272
    const val BTN_RIGHT = 273
    const val BTN_MIDDLE = 274
    const val KEY_ESC = 1
    const val KEY_BACKSPACE = 14
    const val KEY_TAB = 15
    const val KEY_ENTER = 28
    const val KEY_LEFTCTRL = 29
    const val KEY_LEFTALT = 56
    const val KEY_LEFTMETA = 125

    /* Clipboard kinds */
    const val CLIP_UTF8 = 0x00

    /* File ops */
    const val FILE_OFFER = 0x01
    const val FILE_ACCEPT = 0x02
    const val FILE_CHUNK = 0x03
    const val FILE_DONE = 0x04
    const val FILE_CANCEL = 0x05

    external fun nativeInit(): Boolean
    external fun nativeGenerateKeypair(): ByteArray
    external fun nativeParseQrUri(uri: String): Array<String>?
    external fun nativeB64DecodePub(b64: String): ByteArray?

    external fun nativeCreateSession(): Long
    external fun nativeHandshakeMsg1(
        handle: Long,
        localKp: ByteArray,
        serverPub: ByteArray,
        pin: String,
        devName: String
    ): ByteArray?
    external fun nativeHandshakeMsg2(handle: Long, msg2: ByteArray): String?
    external fun nativeAttachTransport(
        handle: Long,
        rawTcpFd: Int,
        isUsb: Boolean,
        peerIp: String?,
        peerPort: Int
    ): Int
    external fun nativeSendReliable(handle: Long, ch: Int, flags: Int, plain: ByteArray): Boolean
    external fun nativeSendRealtime(handle: Long, ch: Int, flags: Int, plain: ByteArray): Boolean
    external fun nativeTcpDecrypt(handle: Long, body: ByteArray): ByteArray?
    external fun nativeUdpPumpOnce(handle: Long): Int
    external fun nativeVideoSendFrame(
        handle: Long,
        directBuf: ByteBuffer,
        offset: Int,
        length: Int,
        ptsUs: Int,
        isKey: Boolean,
        rotIdx: Int
    ): Boolean
    external fun nativeMicStart(handle: Long): Boolean
    external fun nativeMicStop(handle: Long)
    external fun nativeRelayStart(handle: Long): Boolean
    external fun nativeRelayStop(handle: Long)
    external fun nativeDestroySession(handle: Long)
}
