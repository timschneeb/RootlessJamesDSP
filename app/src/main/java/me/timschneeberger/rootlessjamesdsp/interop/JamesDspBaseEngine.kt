package me.timschneeberger.rootlessjamesdsp.interop

import android.content.Context
import android.content.Intent
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import me.timschneeberger.rootlessjamesdsp.R
import me.timschneeberger.rootlessjamesdsp.model.ProcessorMessage
import me.timschneeberger.rootlessjamesdsp.preference.FileLibraryPreference
import me.timschneeberger.rootlessjamesdsp.utils.ConvolverSampleRateFiles
import me.timschneeberger.rootlessjamesdsp.utils.Constants
import me.timschneeberger.rootlessjamesdsp.utils.extensions.ContextExtensions.sendLocalBroadcast
import timber.log.Timber
import java.io.File

abstract class JamesDspBaseEngine(val context: Context, val callbacks: JamesDspWrapper.JamesDspCallbacks? = null) : AutoCloseable {
    abstract var enabled: Boolean

    /**
     * Whether this engine runs the in-process DSP pipeline, including FGSBass.
     * The remote engine drives an external system audio effect that has no
     * FGSBass stage, so the preference namespace is skipped there.
     */
    open val supportsFgsBass: Boolean get() = true

    open var sampleRate: Float = 0.0f
        set(value) {
            field = value
            reportSampleRate(value)
        }

    private val syncScope = CoroutineScope(Dispatchers.IO)
    private val syncMutex = Mutex()
    protected val cache = PreferenceCache(context)

    override fun close() {
        Timber.d("Closing engine")
        reportSampleRate(0f)
        syncScope.cancel()
    }

    open fun syncWithPreferences(forceUpdateNamespaces: Array<String>? = null) {
        syncScope.launch {
            syncWithPreferencesAsync(forceUpdateNamespaces)
        }
    }

    fun clearCache() {
        cache.clear()
    }

    private fun reportSampleRate(value: Float) {
        context.sendLocalBroadcast(Intent(Constants.ACTION_REPORT_SAMPLE_RATE).apply {
            putExtra(Constants.EXTRA_SAMPLE_RATE, value)
        })
    }

    private suspend fun syncWithPreferencesAsync(forceUpdateNamespaces: Array<String>? = null) {
        Timber.d("Synchronizing with preferences... (forced: %s)", forceUpdateNamespaces?.joinToString(";") { it })

        syncMutex.withLock {
            cache.select(Constants.PREF_OUTPUT)
            val outputPostGain = cache.get(R.string.key_output_postgain, 0f)
            val limiterThreshold = cache.get(R.string.key_limiter_threshold, -0.1f)
            val limiterRelease = cache.get(R.string.key_limiter_release, 60f)

            cache.select(Constants.PREF_FGSBASS)
            var fgsBassEnabled = false
            var fgsBassFrequencyHz = Constants.DEFAULT_FGSBASS_FREQUENCY_HZ
            var fgsBassHarmonicsGainDb = Constants.DEFAULT_FGSBASS_HARMONICS_GAIN_DB
            var fgsBassDecay = Constants.DEFAULT_FGSBASS_DECAY
            var fgsBassDynamics = Constants.DEFAULT_FGSBASS_DYNAMICS
            if (supportsFgsBass) {
                fgsBassEnabled = cache.get(R.string.key_fgsbass_enable, false)
                fgsBassFrequencyHz = cache.get(R.string.key_fgsbass_frequency, Constants.DEFAULT_FGSBASS_FREQUENCY_HZ)
                fgsBassHarmonicsGainDb = cache.get(R.string.key_fgsbass_harmonics_gain, Constants.DEFAULT_FGSBASS_HARMONICS_GAIN_DB)
                fgsBassDecay = cache.get(R.string.key_fgsbass_decay, Constants.DEFAULT_FGSBASS_DECAY)
                fgsBassDynamics = cache.get(R.string.key_fgsbass_dynamics, Constants.DEFAULT_FGSBASS_DYNAMICS)
            }

            cache.select(Constants.PREF_CONVOLVER)
            val convolverEnabled = cache.get(R.string.key_convolver_enable, false)
            val convolverFile = cache.get(R.string.key_convolver_file, "")
            val convolverSampleRateFiles = cache.get(R.string.key_convolver_sample_rate_files, "")
            val convolverAdvImp = cache.get(R.string.key_convolver_adv_imp, Constants.DEFAULT_CONVOLVER_ADVIMP)
            val convolverMode = cache.get(R.string.key_convolver_mode, "0").toInt()

            val targets = cache.changedNamespaces.toTypedArray() + (forceUpdateNamespaces ?: arrayOf())
            targets.forEach {
                Timber.i("Committing new changes in namespace '$it'")

                val result = when (it) {
                    Constants.PREF_OUTPUT -> setOutputControl(limiterThreshold, limiterRelease, outputPostGain)
                    Constants.PREF_FGSBASS -> setFgsBass(
                        fgsBassEnabled,
                        fgsBassFrequencyHz,
                        fgsBassHarmonicsGainDb,
                        fgsBassDecay,
                        fgsBassDynamics,
                    )
                    Constants.PREF_CONVOLVER -> {
                        val mappedFile = ConvolverSampleRateFiles.resolve(
                            convolverSampleRateFiles,
                            sampleRate.toInt(),
                            convolverFile,
                        )
                        val selectedFile = mappedFile.takeIf {
                            File(FileLibraryPreference.createFullPathCompat(context, it)).isFile
                        } ?: convolverFile
                        setConvolver(convolverEnabled, selectedFile, convolverMode, convolverAdvImp)
                    }
                    else -> true
                }

                if(!result) {
                    Timber.e("Failed to apply $it")
                }
            }

            cache.markChangesAsCommitted()
            Timber.i("Preferences synchronized")
        }
    }

    fun setConvolver(enable: Boolean, impulseResponsePath: String, optimizationMode: Int, waveEditStr: String): Boolean
    {
        val path = FileLibraryPreference.createFullPathCompat(context, impulseResponsePath)
        val targetSampleRate = sampleRate.toInt()

        // Handle disabled state before everything else
        if(!enable || !File(path).exists() || File(path).isDirectory) {
            setConvolverInternal(false, FloatArray(0), 0, 0, 0, targetSampleRate)
            return true
        }

        val advConv = waveEditStr.split(";")
        val advSetting = IntArray(6)
        advSetting.fill(0)
        advSetting[0] = -80
        advSetting[1] = -100
        try
        {
            if (advConv.size == 6)
            {
                for (i in advConv.indices) advSetting[i] = Integer.valueOf(advConv[i])
            }
            else {
                Timber.w("setConvolver: AdvImp setting has the wrong size (${advConv.size})")
                callbacks?.onConvolverParseError(ProcessorMessage.ConvolverErrorCode.AdvParamsInvalid)
            }
        }
        catch(ex: NumberFormatException) {
            Timber.e("setConvolver: NumberFormatException while parsing AdvImp setting. Using defaults.")
            callbacks?.onConvolverParseError(ProcessorMessage.ConvolverErrorCode.AdvParamsInvalid)
        }

        val info = IntArray(4)
        val imp = JdspImpResToolbox.ReadImpulseResponseToFloat(
            path,
            targetSampleRate,
            info,
            optimizationMode,
            advSetting
        )

        if(imp == null) {
            Timber.e("setConvolver: Failed to read IR")
            setConvolverInternal(false, FloatArray(0), 0, 0, 0, targetSampleRate)
            callbacks?.onConvolverParseError(ProcessorMessage.ConvolverErrorCode.Corrupted)
            return false
        }

        // check frame count
        if(info[1] == 0) {
            Timber.e("setConvolver: IR has no frames")
            setConvolverInternal(false, FloatArray(0), 0, 0, 0, targetSampleRate)
            callbacks?.onConvolverParseError(ProcessorMessage.ConvolverErrorCode.NoFrames)
            return false
        }

        // check if advSetting was invalid
        if(info[3] == 0) {
            Timber.w("setConvolver: advSetting was invalid")
            callbacks?.onConvolverParseError(ProcessorMessage.ConvolverErrorCode.AdvParamsInvalid)
        }

        return setConvolverInternal(true, imp, info[0], info[1], info[2], targetSampleRate)
    }

    // Effect config
    abstract fun setOutputControl(threshold: Float, release: Float, postGain: Float): Boolean

    /**
     * Applies the FGSBass v1.0 configuration to the native processor
     * (US 5,930,373, Figure 4).
     *
     * @param frequencyHz low/high split in Hz (32..256); it also fixes f1 and f3
     * @param harmonicsGainDb level of the residual harmonics in dB (-24..+6)
     * @param decay feedback gain of the non-linear loop (0.15..0.6)
     * @param dynamics residual ratio RR' (0.67..2.0); r = 2 RR' / (2 + RR')
     */
    protected abstract fun setFgsBass(
        enable: Boolean,
        frequencyHz: Float,
        harmonicsGainDb: Float,
        decay: Float,
        dynamics: Float,
    ): Boolean

    protected abstract fun setConvolverInternal(
        enable: Boolean,
        impulseResponse: FloatArray,
        irChannels: Int,
        irFrames: Int,
        irCrc: Int,
        irSampleRate: Int,
    ): Boolean

    protected inner class DummyCallbacks : JamesDspWrapper.JamesDspCallbacks
    {
        override fun onConvolverParseError(errorCode: ProcessorMessage.ConvolverErrorCode) {}
    }

    companion object {
        private val dfMergeFreq = java.text.DecimalFormat("0.00", java.text.DecimalFormatSymbols.getInstance(java.util.Locale.ENGLISH))
        private val dfMergeGain = java.text.DecimalFormat("0.000000", java.text.DecimalFormatSymbols.getInstance(java.util.Locale.ENGLISH))
    }
}
