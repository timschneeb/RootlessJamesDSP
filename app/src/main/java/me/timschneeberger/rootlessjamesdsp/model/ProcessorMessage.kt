package me.timschneeberger.rootlessjamesdsp.model

 class ProcessorMessage {
     enum class Type(val value: Int) {
         Unknown(0),
         ConvolverParseError(5);

         companion object {
             fun fromInt(value: Int) = values().first { it.value == value }
         }
     }

     enum class Param(val value: Int) {
         Unknown(0),
         ConvolverErrorCode(5);

         companion object {
             fun fromInt(value: Int) = values().first { it.value == value }
         }
     }

     enum class ConvolverErrorCode(val value: Int) {
         Unknown(0),
         Corrupted(1),
         NoFrames(2),
         AdvParamsInvalid(3);

         companion object {
             fun fromInt(value: Int) = values().first { it.value == value }
         }
     }

     companion object {
         const val TYPE = "type"
     }
}
