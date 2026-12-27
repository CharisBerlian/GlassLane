package com.genymobile.scrcpy.device;

import org.junit.Assert;
import org.junit.Test;

public class UdpPriorityTest {

    @Test
    public void testFindByName() {
        Assert.assertEquals(UdpPriority.HIGH, UdpPriority.findByName("high"));
        Assert.assertEquals(UdpPriority.NORMAL, UdpPriority.findByName("normal"));
        Assert.assertEquals(UdpPriority.LOW, UdpPriority.findByName("low"));
        Assert.assertNull(UdpPriority.findByName("other"));
    }

    @Test
    public void testWmmUserPriority() {
        // The Wi-Fi access category is derived from the 3 most significant bits
        Assert.assertEquals(4, UdpPriority.HIGH.getTrafficClass() >> 5); // AC_VI
        Assert.assertEquals(0, UdpPriority.NORMAL.getTrafficClass() >> 5); // AC_BE
        Assert.assertEquals(1, UdpPriority.LOW.getTrafficClass() >> 5); // AC_BK
    }
}
