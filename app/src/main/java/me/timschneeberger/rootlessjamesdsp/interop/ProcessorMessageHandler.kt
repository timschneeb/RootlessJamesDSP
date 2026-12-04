package me.timschneeberger.rootlessjamesdsp.interop

import android.content.Context
import android.content.Intent
import me.timschneeberger.rootlessjamesdsp.model.ProcessorMessage
import me.timschneeberger.rootlessjamesdsp.utils.Constants
import me.timschneeberger.rootlessjamesdsp.utils.extensions.ContextExtensions.sendLocalBroadcast
import org.koin.core.component.KoinComponent
import org.koin.core.component.inject
import timber.log.Timber
import java.io.Serializable

class ProcessorMessageHandler : JamesDspWrapper.JamesDspCallbacks, KoinComponent
{
    private val context: Context by inject()

    // Broadcast processor message
    private fun broadcastProcessorMessage(type: ProcessorMessage.Type, params: Map<ProcessorMessage.Param, Serializable>? = null){
        val intent = Intent(Constants.ACTION_PROCESSOR_MESSAGE)
        intent.putExtra(ProcessorMessage.TYPE, type.value)
        params?.forEach { (k, v) ->
            intent.putExtra(k.name, v)
        }
        context.sendLocalBroadcast(intent)
    }

    override fun onConvolverParseError(errorCode: ProcessorMessage.ConvolverErrorCode) {
        broadcastProcessorMessage(ProcessorMessage.Type.ConvolverParseError, mapOf(
            ProcessorMessage.Param.ConvolverErrorCode to errorCode.value
        ))
        Timber.v("onConvolverParseError")
    }
}
