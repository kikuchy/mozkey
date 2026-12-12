import AppKit
import AVFoundation
import Darwin
import NaturalLanguage
import Speech
import SwiftUI

private struct AudioContextSocket {
    func send(_ message: String) -> Bool {
        let directorySize = confstr(_CS_DARWIN_USER_TEMP_DIR, nil, 0)
        guard directorySize > 0 else { return false }
        var directory = [CChar](repeating: 0, count: directorySize)
        guard directory.withUnsafeMutableBufferPointer({ buffer in
            confstr(_CS_DARWIN_USER_TEMP_DIR, buffer.baseAddress, buffer.count)
        }) == directorySize else { return false }
        let path = (String(cString: directory) as NSString)
            .appendingPathComponent("mozkey-audio-variant.sock")
        var address = sockaddr_un()
        let bytes = path.utf8CString
        let pathCapacity = MemoryLayout.size(ofValue: address.sun_path)
        guard bytes.count <= pathCapacity else { return false }
        address.sun_family = sa_family_t(AF_UNIX)
        address.sun_len = UInt8(MemoryLayout.size(ofValue: address) - pathCapacity + bytes.count - 1)
        withUnsafeMutableBytes(of: &address.sun_path) { target in
            bytes.withUnsafeBytes { source in target.copyBytes(from: source) }
        }
        let fd = socket(AF_UNIX, SOCK_DGRAM, 0)
        guard fd >= 0 else { return false }
        defer { close(fd) }
        let length = socklen_t(address.sun_len)
        return message.utf8CString.withUnsafeBytes { data in
            withUnsafePointer(to: &address) { pointer in
                pointer.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    sendto(fd, data.baseAddress, data.count - 1, MSG_DONTWAIT, $0, length) == data.count - 1
                }
            }
        }
    }
}

@MainActor
private enum Recognizer {
    case speech(SpeechTranscriber)
    case dictation(DictationTranscriber)

    static func japanese() async throws -> Self {
        let japanese = Locale(identifier: "ja-JP")
        if SpeechTranscriber.isAvailable,
           let locale = await SpeechTranscriber.supportedLocale(equivalentTo: japanese) {
            return .speech(SpeechTranscriber(locale: locale, preset: .progressiveTranscription))
        }
        if let locale = await DictationTranscriber.supportedLocale(equivalentTo: japanese) {
            return .dictation(DictationTranscriber(locale: locale, preset: .progressiveLongDictation))
        }
        throw AudioContextError.unsupportedLanguage
    }

    var module: any SpeechModule {
        switch self {
        case .speech(let module): module
        case .dictation(let module): module
        }
    }

    func read(_ accept: (AttributedString, Bool) -> Void) async throws {
        switch self {
        case .speech(let transcriber):
            for try await result in transcriber.results {
                try Task.checkCancellation()
                accept(result.text, result.isFinal)
            }
        case .dictation(let transcriber):
            for try await result in transcriber.results {
                try Task.checkCancellation()
                accept(result.text, result.isFinal)
            }
        }
    }
}

@MainActor
private final class AudioContextSession: ObservableObject {
    private struct PreparedRecognition {
        let recognizer: Recognizer
        let analyzer: SpeechAnalyzer
        let format: AVAudioFormat
    }

    @Published var source: AudioSource = .microphone
    @Published var application = ""
    @Published private(set) var status = "停止中"
    @Published private(set) var transcript = ""
    @Published private(set) var active = false
    @Published private(set) var stopping = false

    private let socket = AudioContextSocket()
    private var preparation: Task<PreparedRecognition, any Error>?
    private var task: Task<Void, Never>?
    private var reader: Task<Void, any Error>?
    private var input: AsyncStream<AnalyzerInput>.Continuation?
    private var audioPermissionHint = false
    private var windowVisible = false

    func windowOpened() {
        windowVisible = true
        if task == nil { _ = prepareIfNeeded() }
    }

    func windowClosed() {
        windowVisible = false
        stop()
    }

    func start() {
        guard task == nil else { return }
        let source = source
        let application = application
        active = true
        _ = socket.send("C")
        let preparation = prepareIfNeeded()
        task = Task { await run(source: source, application: application, preparation: preparation) }
    }

    func stop() {
        guard let task else { return }
        stopping = true
        status = "停止中…"
        transcript = ""
        preparation?.cancel()
        task.cancel()
        reader?.cancel()
        input?.finish()
        _ = socket.send("C")
    }

    private func prepareIfNeeded() -> Task<PreparedRecognition, any Error> {
        if let preparation { return preparation }
        status = "音声認識を準備中…"
        let task = Task {
            do {
                let recognizer = try await Recognizer.japanese()
                let module = recognizer.module
                if let installer = try await AssetInventory.assetInstallationRequest(supporting: [module]) {
                    try Task.checkCancellation()
                    status = "日本語認識モデルを準備中…"
                    try await installer.downloadAndInstall()
                }
                try Task.checkCancellation()
                guard let format = await SpeechAnalyzer.bestAvailableAudioFormat(compatibleWith: [module]) else {
                    throw AudioContextError.noInput
                }
                let options = SpeechAnalyzer.Options(priority: .high, modelRetention: .lingering)
                let analyzer = SpeechAnalyzer(modules: [module], options: options)
                try await analyzer.prepareToAnalyze(in: format)
                if !active { status = "認識開始できます" }
                return PreparedRecognition(recognizer: recognizer, analyzer: analyzer, format: format)
            } catch {
                preparation = nil
                if !active { status = error.localizedDescription }
                throw error
            }
        }
        preparation = task
        return task
    }

    private func run(
        source: AudioSource, application: String, preparation: Task<PreparedRecognition, any Error>
    ) async {
        let capture = AudioCapture()
        var analyzer: SpeechAnalyzer?
        var failure: String?
        do {
            let prepared = try await preparation.value
            self.preparation = nil
            analyzer = prepared.analyzer
            try Task.checkCancellation()
            status = "音声の取得を開始中…"
            let (samples, continuation) = AsyncStream<AnalyzerInput>.makeStream(bufferingPolicy: .bufferingNewest(32))
            input = continuation
            let pipe = AudioPipe(target: prepared.format, output: continuation)
            reader = Task {
                try await prepared.recognizer.read { [weak self] text, final in
                    self?.publish(text, final: final)
                }
            }
            // Buffer the first samples while the analyzer attaches to the stream.
            audioPermissionHint = source != .microphone
            try await capture.start(source: source, bundleID: application, pipe: pipe)
            try Task.checkCancellation()
            audioPermissionHint = false
            status = "取得中"
            try await prepared.analyzer.start(inputSequence: samples)
            try await reader?.value
        } catch is CancellationError {
        } catch {
            if !stopping {
                failure = error.localizedDescription
                if audioPermissionHint {
                    failure = "音声取得に失敗しました。システム設定の「画面とシステムオーディオ収録」を確認してください。\n\(error.localizedDescription)"
                }
            }
        }
        await capture.stop()
        reader?.cancel()
        input?.finish()
        if let analyzer { await analyzer.cancelAndFinishNow() }
        _ = socket.send("C")
        task = nil
        reader = nil
        input = nil
        transcript = ""
        active = false
        stopping = false
        audioPermissionHint = false
        status = failure ?? "停止中"
        if windowVisible && failure == nil { _ = prepareIfNeeded() }
    }

    private func publish(_ text: AttributedString, final: Bool) {
        guard !stopping else { return }
        let string = String(text.characters)
        transcript = String(string.suffix(120))
        let tokenizer = NLTokenizer(unit: .word)
        tokenizer.string = string
        tokenizer.setLanguage(.japanese)
        var words: [String] = []
        for range in tokenizer.tokens(for: string.startIndex..<string.endIndex) {
            let term = String(string[range]).precomposedStringWithCanonicalMapping
            if term.utf8.count <= 96 && term.count >= 2 && !words.contains(term) {
                words.append(term)
            }
        }
        let delivered = socket.send((final ? "F\n" : "V\n") + words.suffix(16).joined(separator: "\n"))
        status = delivered ? "取得中・Mozkey 音声版に反映中" : "取得中・入力ソースでMozkey 音声版を選択してください"
    }
}

private struct RunningApp: Identifiable {
    let id: String
    let name: String
}

private struct AudioContextView: View {
    @StateObject private var session = AudioContextSession()
    @State private var applications: [RunningApp] = []

    var body: some View {
        Form {
            Picker("音声ソース", selection: $session.source) {
                ForEach(AudioSource.allCases) { Text($0.rawValue).tag($0) }
            }
            .disabled(session.active)
            if session.source == .application {
                Picker("アプリ", selection: $session.application) {
                    ForEach(applications) { Text($0.name).tag($0.id) }
                }
                .disabled(session.active)
                Button("アプリ一覧を更新", action: refreshApplications)
                    .disabled(session.active)
            }
            Button(session.active ? "停止" : "認識開始") {
                if session.active { session.stop() } else { session.start() }
            }
            .disabled(session.stopping || (session.source == .application && session.application.isEmpty))
            Text(session.status)
            if !session.transcript.isEmpty {
                Text(session.transcript).textSelection(.enabled)
            }
        }
        .formStyle(.grouped)
        .frame(minWidth: 440, minHeight: 220)
        .onAppear {
            session.windowOpened()
            refreshApplications()
        }
        .onDisappear { session.windowClosed() }
    }

    private func refreshApplications() {
        var used = Set<String>()
        applications = NSWorkspace.shared.runningApplications.compactMap { app in
            guard let id = app.bundleIdentifier, let name = app.localizedName,
                  id != Bundle.main.bundleIdentifier, app.activationPolicy == .regular,
                  used.insert(id).inserted else { return nil }
            return RunningApp(id: id, name: name)
        }.sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
        if !applications.contains(where: { $0.id == session.application }) {
            session.application = applications.first?.id ?? ""
        }
    }
}

@main
struct MozkeyAudioContextApp: App {
    var body: some Scene {
        Window("Mozkey 音声コンテキスト", id: "audio-context") {
            AudioContextView()
        }
        .windowResizability(.contentSize)
    }
}
