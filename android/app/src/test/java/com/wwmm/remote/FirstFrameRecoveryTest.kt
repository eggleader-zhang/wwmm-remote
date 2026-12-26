package com.wwmm.remote

import com.wwmm.remote.core.FirstFrameRecovery
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class FirstFrameRecoveryTest {
    private fun ms(value: Long) = value * 1_000_000L

    @Test
    fun missingInitialFrameRetriesWithBoundedBackoffEvenWithoutPackets() {
        val state = FirstFrameRecovery(0)
        assertTrue(state.needsKeyframe)
        for (time in listOf(400L, 1200L, 2800L, 4800L, 6800L)) {
            assertFalse(state.requestDue(ms(time) - 1))
            assertTrue(state.requestDue(ms(time)))
            assertFalse(state.requestDue(ms(time)))
        }
    }

    @Test
    fun queuedKeyframeDoesNotCountAsDecoderOutput() {
        val state = FirstFrameRecovery(0)
        state.keyframeQueued()
        assertFalse(state.needsKeyframe)
        assertTrue(state.awaitingOutput)
        assertTrue(state.requestDue(ms(400)))
        state.frameRendered()
        assertFalse(state.awaitingOutput)
        assertFalse(state.requestDue(ms(30_000)))
    }

    @Test
    fun displayChangeAndLossRearmRecoveryWithoutAcceptingOldOutput() {
        val state = FirstFrameRecovery(0)
        state.keyframeQueued()
        state.frameRendered()
        state.restart(ms(1_000))
        state.frameRendered()
        assertTrue(state.needsKeyframe)
        assertTrue(state.awaitingOutput)
        assertFalse(state.requestDue(ms(1_399)))
        assertTrue(state.requestDue(ms(1_400)))
        state.keyframeQueued()
        state.frameRendered()
        assertFalse(state.requestDue(ms(3_000)))
        state.restart(ms(4_000))
        assertTrue(state.requestDue(ms(4_400)))
    }
}
