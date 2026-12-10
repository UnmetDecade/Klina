import Foundation
import Speech
import AVFoundation
import Darwin

// Klina speech helper. Runs inside a signed .app bundle (LaunchServices) so
// macOS grants microphone and speech-recognition permission, then streams
// protocol-v2 JSON events to the assistant over a Unix socket:
//
//   {"protocol":2,"type":"ASRPartial","event_id":"...",
//    "session_id":"...","utterance_id":"...","sequence":12,
//    "timestamp_monotonic_ms":...,"timestamp_wall_ms":...,
//    "source":"asr","text":"new delta","full_text":"latest candidate"}
//
// Legacy fields `{"rms":...,"text":...}` are still emitted by AudioFrameStats
// consumers for one release. Commands from the assistant:
//   start\n  clear state and begin a recognition task (push-to-talk)
//   reset\n  clear state and stop the current task
//
// Audio capture (AVAudioEngine) is intentionally independent from the ASR
// task lifecycle. The engine runs continuously; a recognition task exists only
// for one utterance. Buffers are copied before they cross the speechQueue
// boundary, because the tap callback's AVAudioPCMBuffer is only valid for the
// duration of that callback.

let socketPath = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : ""
if socketPath.isEmpty {
    exit(2)
}

let fd = socket(AF_UNIX, SOCK_STREAM, 0)
if fd < 0 {
    exit(3)
}
var address = sockaddr_un()
address.sun_family = sa_family_t(AF_UNIX)
withUnsafeMutablePointer(to: &address.sun_path) { pointer in
    pointer.withMemoryRebound(to: CChar.self, capacity: 104) { chars in
        _ = strncpy(chars, socketPath, 103)
    }
}
let addressLength = socklen_t(MemoryLayout<sockaddr_un>.size)
var connected = false
for _ in 0..<60 {
    let result = withUnsafePointer(to: &address) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            connect(fd, $0, addressLength)
        }
    }
    if result == 0 {
        connected = true
        break
    }
    usleep(100_000)
}
if !connected {
    exit(4)
}

// ---------------------------------------------------------------------------
// Event identity, sequencing and sending
//
// Sequence allocation and the write share one lock, so the order of sequence
// numbers on the wire is exactly the order events were serialized: another
// thread cannot allocate a larger number and overtake an earlier event.
// A failed write consumes its sequence and tears down the connection; the
// assistant treats the disconnect as the end of this helper generation and
// resets sequence tracking when it reconnects.
// ---------------------------------------------------------------------------

let sessionId = UUID().uuidString
let sendLock = NSRecursiveLock()
var sequence: UInt64 = 0
var sendFailed = false
let processStart = ProcessInfo.processInfo.systemUptime

func monotonicMillis() -> Int {
    return Int((ProcessInfo.processInfo.systemUptime - processStart) * 1000.0)
}

func wallMillis() -> Int {
    return Int(Date().timeIntervalSince1970 * 1000.0)
}

func writeAllLocked(_ data: Data) -> Bool {
    return data.withUnsafeBytes { raw -> Bool in
        guard let base = raw.bindMemory(to: UInt8.self).baseAddress else {
            return data.isEmpty
        }
        var offset = 0
        while offset < data.count {
            let written = write(fd, base + offset, data.count - offset)
            if written < 0 {
                if errno == EINTR {
                    continue
                }
                return false
            }
            if written == 0 {
                return false
            }
            offset += written
        }
        return true
    }
}

func markSendFailedLocked() {
    sendFailed = true
    fputs("klina_speech_helper: socket write failed\n", stderr)
    shutdown(fd, SHUT_RDWR)
}

func sendLocked(_ object: [String: Any]) {
    guard !sendFailed else {
        return
    }
    guard var line = try? JSONSerialization.data(withJSONObject: object) else {
        return
    }
    line.append(0x0a)
    if !writeAllLocked(line) {
        markSendFailedLocked()
    }
}

func send(_ object: [String: Any]) {
    sendLock.lock()
    defer { sendLock.unlock() }
    sendLocked(object)
}

func sendEvent(_ type: String, source: String, utterance: String = "",
               fields: [String: Any] = [:]) {
    sendLock.lock()
    defer { sendLock.unlock() }
    guard !sendFailed else {
        return
    }
    sequence += 1
    var object: [String: Any] = [
        "protocol": 2,
        "type": type,
        "event_id": UUID().uuidString,
        "session_id": sessionId,
        "utterance_id": utterance,
        "turn_id": "",
        "timestamp_monotonic_ms": monotonicMillis(),
        "timestamp_wall_ms": wallMillis(),
        "source": source,
        "sequence": Int(sequence),
    ]
    for (key, value) in fields {
        object[key] = value
    }
    sendLocked(object)
}

func sendError(_ code: String, _ message: String, stage: String,
               utterance: String = "") {
    sendEvent("ASRError", source: "asr", utterance: utterance,
              fields: [
                  "error_code": code,
                  "message": message,
                  "stage": stage,
              ])
}

// ---------------------------------------------------------------------------
// Permissions
// ---------------------------------------------------------------------------

func requestSpeechAuthorization() -> Bool {
    let semaphore = DispatchSemaphore(value: 0)
    var authorized = false
    SFSpeechRecognizer.requestAuthorization { status in
        authorized = status == .authorized
        semaphore.signal()
    }
    _ = semaphore.wait(timeout: .now() + 60)
    return authorized
}

func requestMicrophone() -> Bool {
    let semaphore = DispatchSemaphore(value: 0)
    var granted = false
    AVCaptureDevice.requestAccess(for: .audio) { allowed in
        granted = allowed
        semaphore.signal()
    }
    _ = semaphore.wait(timeout: .now() + 60)
    return granted
}

if !requestSpeechAuthorization() {
    sendError("SPEECH_PERMISSION_DENIED",
              "speech recognition permission was not granted",
              stage: "permission")
    exit(5)
}
if !requestMicrophone() {
    sendError("MICROPHONE_PERMISSION_DENIED",
              "microphone permission was not granted",
              stage: "permission")
    exit(6)
}
guard let recognizer = SFSpeechRecognizer(locale: Locale(identifier: "zh-CN")),
      recognizer.isAvailable else {
    sendError("ASR_UNAVAILABLE", "zh-CN speech recognizer is unavailable",
              stage: "availability")
    exit(7)
}
if !recognizer.supportsOnDeviceRecognition {
    sendError("ON_DEVICE_ASR_UNAVAILABLE",
              "on-device zh-CN recognition is unavailable",
              stage: "availability")
    exit(8)
}

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------

enum RecognitionPhase {
    case idle
    case starting
    case active
    case finalizing
}

let lock = NSRecursiveLock()
let speechQueue = DispatchQueue(label: "klina.speech.setup")
let engine = AVAudioEngine()
var request: SFSpeechAudioBufferRecognitionRequest?
var task: SFSpeechRecognitionTask?
var phase: RecognitionPhase = .idle
var generation = 0
var utteranceId = ""
var utteranceStartedAt = Date.distantPast
// A new tap utterance is staged here until the serial speechQueue can retire
// the previous task. This prevents a late final callback from the old task
// from being labelled with the new utterance id.
var pendingUtteranceId = ""
var pendingUtteranceStartedAt = Date.distantPast
var finalizeStartedAt = Date.distantPast
var lastTranscript = ""
var pendingText = ""
var pendingRms: Float = 0
var running = true
var lastVoiceAt = Date.distantPast
// Push-to-talk starts recognition before any voice arrives; the silence
// hangover must not end that utterance until the user actually speaks, or an
// armed command would time out after 1.4 s of thinking time.
var voiceHeardInUtterance = false
// The assistant armed the microphone and is waiting for the first voiced
// buffer; recognition starts there, not on the arm itself.
var armedListening = false
var droppedBuffers = 0
var pendingBuffers = 0
var reportedResults = 0
var reportedErrors = 0
var engineRunning = false
var bufferErrorReported = false
var recoveryInFlight = false
// A failed recognition (for example Siri/Dictation disabled) must not be
// retried on every 100 ms audio buffer: hold automatic starts for a few
// seconds. An explicit push-to-talk `start` clears this.
var recognitionRetryAfter = Date.distantPast

let voiceThreshold: Float = 0.010
let silenceHangover: TimeInterval = 1.4
let finalizeTimeout: TimeInterval = 2.0
let maxPendingBuffers = 32

func durationMillis(since start: Date) -> Int {
    return max(0, Int(Date().timeIntervalSince(start) * 1000.0))
}

// Copy the tap buffer into memory owned by this closure. The original
// AVAudioPCMBuffer is only valid during the installTap callback.
func copyBuffer(_ buffer: AVAudioPCMBuffer) -> AVAudioPCMBuffer? {
    guard buffer.frameLength > 0,
          buffer.format.channelCount > 0 else {
        return nil
    }
    guard let copy = AVAudioPCMBuffer(pcmFormat: buffer.format,
                                      frameCapacity: buffer.frameLength) else {
        return nil
    }
    copy.frameLength = buffer.frameLength
    guard let source = buffer.floatChannelData,
          let destination = copy.floatChannelData else {
        return nil
    }
    let channelCount = Int(buffer.format.channelCount)
    let bytesPerChannel = Int(buffer.frameLength) * MemoryLayout<Float>.size
    for channel in 0..<channelCount {
        memcpy(destination[channel], source[channel], bytesPerChannel)
    }
    return copy
}

func reportBufferErrorLocked() {
    if bufferErrorReported {
        return
    }
    bufferErrorReported = true
    sendError("AUDIO_FORMAT_UNSUPPORTED",
              "the microphone buffer is not Float32 PCM",
              stage: "audio_capture", utterance: utteranceId)
}

func cancelRecognitionLocked(_ reason: String) {
    let hadState = phase != .idle || request != nil || task != nil
    let endedUtterance = utteranceId
    let startedAt = utteranceStartedAt
    if !hadState {
        return
    }
    phase = .idle
    let oldTask = task
    request = nil
    task = nil
    oldTask?.cancel()
    lastTranscript = ""
    pendingText = ""
    if !endedUtterance.isEmpty {
        sendEvent("UtteranceFinalized", source: "vad",
                  utterance: endedUtterance,
                  fields: [
                      "reason": reason,
                      "duration_ms": durationMillis(since: startedAt),
                  ])
    }
    utteranceId = ""
}

func finishRecognitionLocked(finalText: String) {
    let endedUtterance = utteranceId
    let startedAt = utteranceStartedAt
    phase = .idle
    request = nil
    task = nil
    lastTranscript = ""
    pendingText = ""
    if !endedUtterance.isEmpty {
        let duration = durationMillis(since: startedAt)
        sendEvent("ASRFinal", source: "asr", utterance: endedUtterance,
                  fields: [
                      "text": finalText,
                      "full_text": finalText,
                      "is_final": true,
                      "reason": "asr_final",
                      "duration_ms": duration,
                  ])
        sendEvent("UtteranceFinalized", source: "asr",
                  utterance: endedUtterance,
                  fields: [
                      "reason": "asr_final",
                      "duration_ms": duration,
                  ])
    }
    utteranceId = ""
}

func failRecognitionLocked(_ code: String, _ message: String) {
    let endedUtterance = utteranceId
    let startedAt = utteranceStartedAt
    phase = .idle
    request = nil
    task = nil
    lastTranscript = ""
    pendingText = ""
    if !endedUtterance.isEmpty {
        let duration = durationMillis(since: startedAt)
        sendError(code, message, stage: "asr", utterance: endedUtterance)
        sendEvent("UtteranceFinalized", source: "asr",
                  utterance: endedUtterance,
                  fields: [
                      "reason": "asr_error",
                      "duration_ms": duration,
                  ])
    } else {
        sendError(code, message, stage: "asr")
    }
    utteranceId = ""
    recognitionRetryAfter = Date().addingTimeInterval(5.0)
}

func startRecognitionLocked(initialBuffer: AVAudioPCMBuffer?, reason: String,
                            newUtterance: Bool, speechRms: Float? = nil) {
    let hadTask = phase == .active || phase == .finalizing
        || request != nil || task != nil
    if hadTask {
        cancelRecognitionLocked("restart")
    }
    if !pendingUtteranceId.isEmpty {
        utteranceId = pendingUtteranceId
        utteranceStartedAt = pendingUtteranceStartedAt
        pendingUtteranceId = ""
        pendingUtteranceStartedAt = Date.distantPast
    } else if utteranceId.isEmpty || newUtterance {
        utteranceId = UUID().uuidString
        utteranceStartedAt = Date()
    }
    voiceHeardInUtterance = false
    if !utteranceId.isEmpty {
        var fields: [String: Any] = ["reason": reason]
        if let speechRms {
            fields["rms"] = Double(speechRms)
        }
        sendEvent("SpeechStarted", source: "vad", utterance: utteranceId,
                  fields: fields)
    }

    generation += 1
    let myGeneration = generation

    let newRequest = SFSpeechAudioBufferRecognitionRequest()
    newRequest.shouldReportPartialResults = true
    newRequest.requiresOnDeviceRecognition = true
    newRequest.contextualStrings = [
        "查阅一下今天的天气", "今天的天气", "天气",
        "把客厅的灯调暗", "打开客厅的灯", "关闭客厅的灯",
        "打开卧室台灯", "关闭卧室台灯", "调暗卧室台灯",
        "客厅主灯", "卧室台灯", "书房风扇", "入户门锁",
    ]
    newRequest.taskHint = .dictation
    request = newRequest
    lastTranscript = ""
    pendingText = ""
    phase = .active
    if let initialBuffer {
        newRequest.append(initialBuffer)
    }

    task = recognizer.recognitionTask(with: newRequest) { result, error in
        handleRecognition(result: result, error: error,
                          myGeneration: myGeneration)
    }
    sendEvent("ASRStarted", source: "asr", utterance: utteranceId,
              fields: ["reason": reason])
}

func handleRecognition(result: SFSpeechRecognitionResult?, error: Error?,
                       myGeneration: Int) {
    lock.lock()
    defer { lock.unlock() }
    guard myGeneration == generation, phase != .idle else {
        return
    }

    var partial: (delta: String, full: String)?
    var finalText: String?
    var failure: (code: String, message: String)?

    if let result {
        let text = result.bestTranscription.formattedString
        var delta = ""
        if text.hasPrefix(lastTranscript) {
            delta = String(text.dropFirst(lastTranscript.count))
        } else if !lastTranscript.hasSuffix(text) {
            delta = text
        }
        lastTranscript = text
        if !delta.isEmpty {
            pendingText += delta
            partial = (delta, text)
        }
        if result.isFinal {
            finalText = text.isEmpty ? pendingText : text
        }
        if reportedResults < 20 {
            reportedResults += 1
            send(["debug": "gen \(myGeneration) final=\(result.isFinal) chars=\(text.count)"])
        }
    }

    if let error {
        if reportedErrors < 8 {
            reportedErrors += 1
            let nsError = error as NSError
            send(["debug": "recognition error domain=\(nsError.domain) code=\(nsError.code)"])
        }
        failure = ("ASR_RECOGNITION_ERROR", error.localizedDescription)
    }

    if let finalText {
        finishRecognitionLocked(finalText: finalText)
    } else if let failure {
        failRecognitionLocked(failure.code, failure.message)
    } else if let partial {
        sendEvent("ASRPartial", source: "asr", utterance: utteranceId,
                  fields: [
                      "text": partial.delta,
                      "full_text": partial.full,
                      "is_final": false,
                  ])
    }
}

// ---------------------------------------------------------------------------
// Audio capture
// ---------------------------------------------------------------------------

let input = engine.inputNode
let format = input.outputFormat(forBus: 0)
let audioTap: AVAudioNodeTapBlock = { buffer, _ in
    guard let samples = buffer.floatChannelData?[0] else {
        lock.lock()
        reportBufferErrorLocked()
        lock.unlock()
        return
    }
    let count = Int(buffer.frameLength)
    if count == 0 {
        return
    }
    var sum: Float = 0
    for index in 0..<count {
        let value = samples[index]
        sum += value * value
    }
    let rawRms = sqrt(sum / Float(count))
    let scaled = min(Float(1.0), rawRms * 4.0)
    let hasVoice = rawRms >= voiceThreshold

    var startBuffer: AVAudioPCMBuffer?
    var appendBuffer: AVAudioPCMBuffer?
    var shouldStart = false
    var speechRms: Float = 0
    var startReason = "voice_threshold"

    lock.lock()
    pendingRms = max(pendingRms, scaled)
    if hasVoice {
        lastVoiceAt = Date()
        voiceHeardInUtterance = true
    }
    if hasVoice && (phase == .idle || phase == .finalizing)
        && Date() >= recognitionRetryAfter {
        // Stage a new utterance without touching the current utterance/task.
        // If the old task is finalizing, its final callback must still be
        // labelled with the old utterance id; speechQueue retires it before
        // this staged id is promoted in startRecognitionLocked.
        if let copied = copyBuffer(buffer) {
            pendingUtteranceId = UUID().uuidString
            pendingUtteranceStartedAt = Date()
            phase = .starting
            lastTranscript = ""
            pendingText = ""
            startBuffer = copied
            shouldStart = true
            speechRms = scaled
            // A push-to-talk arm waits for real voice; the first voiced
            // buffer opens the utterance, so SpeechStarted always means the
            // user is talking.
            startReason = armedListening ? "push_to_talk" : "voice_threshold"
            armedListening = false
        } else {
            reportBufferErrorLocked()
        }
    } else if hasVoice && (phase == .active || phase == .starting) {
        if pendingBuffers < maxPendingBuffers {
            appendBuffer = copyBuffer(buffer)
            if appendBuffer == nil {
                reportBufferErrorLocked()
            } else {
                pendingBuffers += 1
            }
        } else {
            droppedBuffers += 1
        }
    }
    lock.unlock()

    if shouldStart {
        speechQueue.async {
            lock.lock()
            startRecognitionLocked(initialBuffer: startBuffer,
                                   reason: startReason,
                                   newUtterance: false,
                                   speechRms: speechRms)
            lock.unlock()
        }
    }
    if let appendBuffer {
        speechQueue.async {
            lock.lock()
            if phase == .active || phase == .starting {
                request?.append(appendBuffer)
            }
            pendingBuffers = max(0, pendingBuffers - 1)
            lock.unlock()
        }
    }
}
input.installTap(onBus: 0, bufferSize: 1024, format: format, block: audioTap)

engine.prepare()
do {
    try engine.start()
    engineRunning = true
    sendEvent("Hello", source: "helper",
              fields: [
                  "protocol": 2,
                  "helper": "klina_speech_helper",
                  "locale": "zh-CN",
                  "on_device": true,
                  "audio_sample_rate": format.sampleRate,
                  "audio_channels": format.channelCount,
              ])
    sendEvent("AudioDeviceReady", source: "audio_capture",
              fields: [
                  "sample_rate": format.sampleRate,
                  "channels": format.channelCount,
                  "format": "float32",
              ])
    sendEvent("AudioCaptureStarted", source: "audio_capture")
} catch {
    sendError("AUDIO_ENGINE_START_FAILED",
              "audio engine failed: \(error.localizedDescription)",
              stage: "audio_capture")
    exit(9)
}

func scheduleAudioRecovery() {
    if recoveryInFlight {
        return
    }
    recoveryInFlight = true
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
        let newFormat = input.outputFormat(forBus: 0)
        guard newFormat.sampleRate > 0, newFormat.channelCount > 0 else {
            recoveryInFlight = false
            sendError("AUDIO_RECOVERY_FAILED",
                      "no audio input format is available after the device change",
                      stage: "audio_capture")
            return
        }
        do {
            lock.lock()
            engineRunning = false
            lock.unlock()
            engine.stop()
            input.removeTap(onBus: 0)
            input.installTap(onBus: 0, bufferSize: 1024, format: newFormat,
                             block: audioTap)
            engine.prepare()
            try engine.start()
            lock.lock()
            engineRunning = true
            lock.unlock()
            recoveryInFlight = false
            sendEvent("AudioDeviceReady", source: "audio_capture",
                      fields: [
                          "sample_rate": newFormat.sampleRate,
                          "channels": newFormat.channelCount,
                          "format": "float32",
                          "reason": "recovered",
                      ])
            sendEvent("AudioCaptureStarted", source: "audio_capture",
                      fields: ["reason": "recovered"])
        } catch {
            recoveryInFlight = false
            sendError("AUDIO_RECOVERY_FAILED",
                      "audio engine recovery failed: \(error.localizedDescription)",
                      stage: "audio_capture")
        }
    }
}

NotificationCenter.default.addObserver(
    forName: .AVAudioEngineConfigurationChange,
    object: engine, queue: .main) { _ in
        lock.lock()
        let wasRunning = engineRunning
        engineRunning = false
        if phase != .idle {
            cancelRecognitionLocked("audio_device_lost")
        }
        pendingUtteranceId = ""
        pendingUtteranceStartedAt = Date.distantPast
        lock.unlock()
        if wasRunning {
            sendEvent("AudioDeviceLost", source: "audio_capture",
                      fields: [
                          "error_code": "AUDIO_DEVICE_LOST",
                          "message": "the audio input configuration changed",
                      ])
            scheduleAudioRecovery()
        }
    }

// ---------------------------------------------------------------------------
// Periodic statistics and VAD
// ---------------------------------------------------------------------------

let emitter = DispatchSource.makeTimerSource(
    queue: DispatchQueue(label: "klina.frames"))
emitter.schedule(deadline: .now(), repeating: .milliseconds(60))
emitter.setEventHandler {
    lock.lock()
    let rms = pendingRms
    let dropped = droppedBuffers
    let queued = pendingBuffers
    let currentPhase = phase
    let currentUtterance = utteranceId
    pendingRms = 0
    droppedBuffers = 0
    lock.unlock()
    sendEvent("AudioFrameStats", source: "audio_capture",
              utterance: currentUtterance,
              fields: [
                  "rms": Double(rms),
                  "dropped_frames": dropped,
                  "pending_buffers": queued,
                  "phase": String(describing: currentPhase),
              ])
}

let vadTimer = DispatchSource.makeTimerSource(
    queue: DispatchQueue(label: "klina.vad"))
vadTimer.schedule(deadline: .now() + .milliseconds(200),
                  repeating: .milliseconds(200))
vadTimer.setEventHandler {
    lock.lock()
    if phase == .active && voiceHeardInUtterance
        && Date().timeIntervalSince(lastVoiceAt) > silenceHangover {
        phase = .finalizing
        finalizeStartedAt = Date()
        request?.endAudio()
        sendEvent("SpeechEnded", source: "vad", utterance: utteranceId,
                  fields: [
                      "reason": "silence_hangover",
                      "duration_ms": durationMillis(since: utteranceStartedAt),
                  ])
    } else if phase == .finalizing
        && Date().timeIntervalSince(finalizeStartedAt) > finalizeTimeout {
        let timedOutUtterance = utteranceId
        let startedAt = utteranceStartedAt
        cancelRecognitionLocked("final_timeout")
        sendError("ASR_FINAL_TIMEOUT",
                  "speech recognition did not return a final result",
                  stage: "asr", utterance: timedOutUtterance)
        sendEvent("UtteranceFinalized", source: "asr",
                  utterance: timedOutUtterance,
                  fields: [
                      "reason": "final_timeout",
                      "duration_ms": durationMillis(since: startedAt),
                  ])
    }
    lock.unlock()
}
vadTimer.resume()

// ---------------------------------------------------------------------------
// Commands from the assistant
// ---------------------------------------------------------------------------

DispatchQueue.global(qos: .userInitiated).async {
    var lineBuffer = [UInt8]()
    var chunk = [UInt8](repeating: 0, count: 512)
    while running {
        let received = chunk.withUnsafeMutableBytes { raw in
            read(fd, raw.baseAddress, raw.count)
        }
        if received <= 0 {
            break
        }
        for index in 0..<received {
            if chunk[index] == 0x0a {
                let line = String(bytes: lineBuffer, encoding: .utf8) ?? ""
                lineBuffer.removeAll(keepingCapacity: true)
                let command = line.trimmingCharacters(in: .whitespaces)
                if command == "reset" || command == "start" {
                    speechQueue.async {
                        lock.lock()
                        cancelRecognitionLocked("reset")
                        pendingUtteranceId = ""
                        pendingUtteranceStartedAt = Date.distantPast
                        pendingText = ""
                        pendingRms = 0
                        lastVoiceAt = Date.distantPast
                        armedListening = false
                        if command == "start" {
                            // Arm only: the first voiced buffer starts the
                            // utterance, so a silent arm never produces a
                            // spurious "No speech detected" error.
                            armedListening = true
                            recognitionRetryAfter = Date.distantPast
                        }
                        lock.unlock()
                    }
                }
            } else {
                lineBuffer.append(chunk[index])
            }
        }
    }
    exit(0)
}

dispatchMain()
