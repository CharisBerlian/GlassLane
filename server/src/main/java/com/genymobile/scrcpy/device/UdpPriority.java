package com.genymobile.scrcpy.device;

/**
 * Priority of the UDP video stream over the other traffic of the device.
 * <p>
 * A smaller send buffer bounds the amount of video queued ahead of the other traffic when the network is slow.
 */
public enum UdpPriority {
    HIGH("high", 0x88, 512 * 1024), // DSCP AF41 (WMM AC_VI)
    NORMAL("normal", 0, 96 * 1024), // default DSCP (WMM AC_BE)
    LOW("low", 0x20, 96 * 1024); // DSCP CS1 (WMM AC_BK)

    private final String name;
    private final int trafficClass;
    private final int sendBufferSize;

    UdpPriority(String name, int trafficClass, int sendBufferSize) {
        this.name = name;
        this.trafficClass = trafficClass;
        this.sendBufferSize = sendBufferSize;
    }

    int getTrafficClass() {
        return trafficClass;
    }

    int getSendBufferSize() {
        return sendBufferSize;
    }

    public String getName() {
        return name;
    }

    public static UdpPriority findByName(String name) {
        for (UdpPriority priority : values()) {
            if (priority.name.equals(name)) {
                return priority;
            }
        }
        return null;
    }
}
