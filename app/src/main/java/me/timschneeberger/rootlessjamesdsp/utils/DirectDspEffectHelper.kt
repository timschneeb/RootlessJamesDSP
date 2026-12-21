package me.timschneeberger.rootlessjamesdsp.utils

import android.content.Context
import android.media.audiofx.DynamicsProcessing
import android.os.Build
import androidx.annotation.RequiresApi
import me.timschneeberger.rootlessjamesdsp.R
import me.timschneeberger.rootlessjamesdsp.interop.PreferenceCache
import timber.log.Timber
import kotlin.math.max
import kotlin.math.min

/**
 * Fallback processor for apps (such as Spotify) whose audio stream uses AAudio/PCM_FLOAT
 * and does not get routed into REMOTE_SUBMIX on some Samsung / Android 13 devices.
 *
 * Instead of muting the app with -200 dB input gain (causing silence), this configures the
 * already-attached DynamicsProcessing effect directly with the user's EQ, bass boost,
 * output gain, and limiter settings from RootlessJamesDSP preferences.
 */
@RequiresApi(Build.VERSION_CODES.P)
object DirectDspEffectHelper {

    val DIRECT_DSP_PACKAGES = setOf(
        "com.spotify.music",
        "com.spotify.lite"
    )

    private const val EQ_BAND_COUNT = 15

    fun isDirectDspPackage(packageName: String): Boolean {
        return DIRECT_DSP_PACKAGES.contains(packageName)
    }

    fun buildConfig(): DynamicsProcessing.Config {
        return DynamicsProcessing.Config.Builder(
            DynamicsProcessing.VARIANT_FAVOR_FREQUENCY_RESOLUTION,
            /* channelCount */ 2,
            /* preEqInUse */ false,
            /* preEqBandCount */ 0,
            /* mbcInUse */ false,
            /* mbcBandCount */ 0,
            /* postEqInUse */ true,
            /* postEqBandCount */ EQ_BAND_COUNT,
            /* limiterInUse */ true
        ).build()
    }

    fun applyPreferences(context: Context, effect: DynamicsProcessing, packageName: String) {
        try {
            val cache = PreferenceCache(context)

            cache.select(Constants.PREF_OUTPUT)
            val outputPostGain = cache.get(R.string.key_output_postgain, 0f)
            val limiterThreshold = cache.get(R.string.key_limiter_threshold, -0.1f)
            val limiterRelease = cache.get(R.string.key_limiter_release, 60f)

            cache.select(Constants.PREF_BASS)
            val bassEnabled = cache.get(R.string.key_bass_enable, false)
            val bassMaxGain = cache.get(R.string.key_bass_max_gain, 5f)

            cache.select(Constants.PREF_EQ)
            val eqEnabled = cache.get(R.string.key_eq_enable, false)
            val eqBandsStr = cache.get(R.string.key_eq_bands, Constants.DEFAULT_EQ)

            val parts = eqBandsStr.split(";")
            val freqs = FloatArray(EQ_BAND_COUNT)
            val gains = FloatArray(EQ_BAND_COUNT)
            val defaultParts = Constants.DEFAULT_EQ.split(";")

            for (i in 0 until EQ_BAND_COUNT) {
                freqs[i] = parts.getOrNull(i)?.toFloatOrNull()
                    ?: defaultParts[i].toFloat()
                gains[i] = if (eqEnabled) {
                    parts.getOrNull(i + EQ_BAND_COUNT)?.toFloatOrNull() ?: 0f
                } else {
                    0f
                }
            }

            // Apply bass boost smoothly onto the low bands when enabled
            if (bassEnabled && bassMaxGain > 0f) {
                val boost = min(bassMaxGain, 12f)
                for (i in 0 until EQ_BAND_COUNT) {
                    val f = freqs[i]
                    val weight = when {
                        f <= 65f -> 1.0f
                        f <= 105f -> 0.75f
                        f <= 170f -> 0.40f
                        f <= 260f -> 0.15f
                        else -> 0f
                    }
                    gains[i] += boost * weight
                }
            }

            // Clamp final per-band gains to safe DynamicsProcessing range
            val maxPositiveGain = gains.maxOrNull()?.coerceAtLeast(0f) ?: 0f
            val headroomCompensation = if (maxPositiveGain > 0f) -min(maxPositiveGain * 0.5f, 4f) else 0f
            val safeInputGain = max(-18f, min(12f, outputPostGain + headroomCompensation))

            effect.setInputGainAllChannelsTo(safeInputGain)

            val postEq = DynamicsProcessing.Eq(true, true, EQ_BAND_COUNT)
            for (i in 0 until EQ_BAND_COUNT) {
                val cutoff = when {
                    i < EQ_BAND_COUNT - 1 -> (freqs[i] + freqs[i + 1]) * 0.5f
                    else -> 20000f
                }
                val bandGain = max(-15f, min(15f, gains[i]))
                postEq.setBand(i, DynamicsProcessing.EqBand(true, cutoff, bandGain))
            }
            effect.setPostEqAllChannelsTo(postEq)

            val limiter = DynamicsProcessing.Limiter(
                /* inUse */ true,
                /* enabled */ true,
                /* linkGroup */ 0,
                /* attackTime */ 1f,
                /* releaseTime */ max(10f, min(1000f, limiterRelease)),
                /* ratio */ 10f,
                /* threshold */ max(-30f, min(0f, limiterThreshold)),
                /* postGain */ 0f
            )
            effect.setLimiterAllChannelsTo(limiter)
            effect.enabled = true

            Timber.i(
                "DirectDSP applied to %s (eq=%s, bass=%s/+%.1fdB, inputGain=%.1fdB, lim=%.1fdB)",
                packageName, eqEnabled, bassEnabled, bassMaxGain, safeInputGain, limiterThreshold
            )
        } catch (ex: Exception) {
            Timber.e(ex, "Failed to apply DirectDSP settings for $packageName")
            try {
                effect.setInputGainAllChannelsTo(0f)
                effect.enabled = true
            } catch (_: Exception) {
            }
        }
    }
}
