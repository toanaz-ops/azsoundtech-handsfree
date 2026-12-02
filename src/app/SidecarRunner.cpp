#include "app/SidecarRunner.h"

#include <juce_events/juce_events.h>

#include <chrono>
#include <thread>

namespace
{
constexpr size_t kMaxOutputBytes = 8u * 1024u * 1024u;
constexpr int kStopThreadTimeoutMs = 5000;
}

juce::String sanitiseCopilotQuestion (const juce::String& question)
{
    juce::String spaced;
    for (auto p = question.getCharPointer(); ! p.isEmpty(); ++p)
    {
        const auto c = *p;
        if (c == '"')
            spaced += '\'';
        else if (c < 32 || c == 127 || (c >= 0x80 && c < 0xA0) || c == 0x2028 || c == 0x2029)
            spaced += ' ';
        else
            spaced += juce::String::charToString (c);
    }

    // Collapse every whitespace run (tabs and line breaks are already spaces).
    juce::StringArray words;
    words.addTokens (spaced, " ", "");
    words.removeEmptyStrings();
    auto out = words.joinIntoString (" ").trim();

    while (out.endsWithChar ('\\'))
        out = out.dropLastCharacters (1).trimEnd();

    if (out.length() > 2000)
        out = out.substring (0, 2000).trimEnd();
    while (out.endsWithChar ('\\'))
        out = out.dropLastCharacters (1).trimEnd();
    return out;
}

bool isValidCopilotModel (const juce::String& model)
{
    if (model.isEmpty() || model.length() > 128)
        return false;
    if (! juce::CharacterFunctions::isLetterOrDigit (model[0]) || model[0] >= 0x80)
        return false;
    return model.containsOnly ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:/-");
}

bool isValidCopilotBaseUrl (const juce::String& url)
{
    if (url.length() > 512 || ! (url.startsWith ("http://") || url.startsWith ("https://")))
        return false;

    // No userinfo (user:pass@host): the authority ends at the first / ? or #.
    {
        const auto rest = url.fromFirstOccurrenceOf ("://", false, false);
        const auto authority = rest.upToFirstOccurrenceOf ("/", false, false)
                                   .upToFirstOccurrenceOf ("?", false, false)
                                   .upToFirstOccurrenceOf ("#", false, false);
        if (authority.containsChar ('@'))
            return false;
    }
    for (auto p = url.getCharPointer(); ! p.isEmpty(); ++p)
    {
        const auto c = *p;
        if (c <= 32 || c == 127 || (c >= 0x80 && c < 0xA0) || c == '"' || c == '\'' || c == '`'
            || c == 0x2028 || c == 0x2029 || juce::CharacterFunctions::isWhitespace (c))
            return false;
    }
    return true;
}

namespace
{
// "127.x.y.z" with four decimal octets (no shorthand: "127.1" is refused, the safe direction).
bool isLoopbackIpv4 (const juce::String& host)
{
    const auto parts = juce::StringArray::fromTokens (host, ".", "");
    if (parts.size() != 4)
        return false;
    for (int i = 0; i < 4; ++i)
    {
        const auto& d = parts[i];
        if (d.isEmpty() || d.length() > 3 || ! d.containsOnly ("0123456789") || d.getIntValue() > 255)
            return false;
    }
    return parts[0].getIntValue() == 127;
}

// "::1" in any of its zero-padded spellings (the address comes from isValidCopilotBaseUrl: no spaces, no userinfo).
bool isLoopbackIpv6 (juce::String host)
{
    host = host.toLowerCase();
    if (! host.containsOnly ("0123456789abcdef:"))
        return false;
    juce::StringArray groups;
    const auto dbl = host.indexOf ("::");
    if (dbl >= 0)
    {
        if (host.indexOf (dbl + 1, "::") >= 0 && host.indexOf (dbl + 2, "::") >= 0)
            return false;
        auto left = juce::StringArray::fromTokens (host.substring (0, dbl), ":", "");
        auto right = juce::StringArray::fromTokens (host.substring (dbl + 2), ":", "");
        left.removeEmptyStrings();
        right.removeEmptyStrings();
        if (left.size() + right.size() > 7)
            return false;
        groups = left;
        for (int i = left.size() + right.size(); i < 8; ++i)
            groups.add ("0");
        groups.addArray (right);
    }
    else
        groups = juce::StringArray::fromTokens (host, ":", "");
    if (groups.size() != 8)
        return false;
    for (int i = 0; i < 8; ++i)
    {
        if (groups[i].isEmpty() || groups[i].length() > 4)
            return false;
        const auto v = groups[i].getHexValue32();
        if (i < 7 ? v != 0 : v != 1)
            return false;
    }
    return true;
}
}

bool isActBaseUrlAllowed (const juce::String& url)
{
    if (! isValidCopilotBaseUrl (url))
        return false;
    if (url.startsWith ("https://"))
        return true;
    // Plain http: loopback hosts only. isValidCopilotBaseUrl already refused userinfo, spaces and control characters.
    auto authority = url.fromFirstOccurrenceOf ("://", false, false)
                         .upToFirstOccurrenceOf ("/", false, false)
                         .upToFirstOccurrenceOf ("?", false, false)
                         .upToFirstOccurrenceOf ("#", false, false);
    juce::String host;
    if (authority.startsWithChar ('['))
    {
        const auto close = authority.indexOfChar (']');
        if (close < 0)
            return false;
        const auto rest = authority.substring (close + 1);
        if (rest.isNotEmpty() && (! rest.startsWithChar (':') || ! rest.substring (1).containsOnly ("0123456789")))
            return false;
        return isLoopbackIpv6 (authority.substring (1, close));
    }
    host = authority.upToFirstOccurrenceOf (":", false, false);
    const auto port = authority.fromFirstOccurrenceOf (":", false, false);
    if (authority.containsChar (':') && ! port.containsOnly ("0123456789"))
        return false;
    host = host.toLowerCase();
    while (host.endsWithChar ('.'))
        host = host.dropLastCharacters (1);
    return host == "localhost" || isLoopbackIpv4 (host);
}

namespace
{
// Shared by the ask and supervise builders so the two cannot drift: true when
// provider / model / baseUrl are an acceptable combination.
bool isValidProviderRequest (const CopilotRequest& request, bool& openaiOut)
{
    const bool openai = request.provider == "openai_compatible";
    openaiOut = openai;
    if (! (openai || request.provider == "anthropic"))
        return false;

    if (request.model.isNotEmpty() && ! isValidCopilotModel (request.model))
        return false;

    if (openai)
        return request.model.isNotEmpty() && isValidCopilotBaseUrl (request.baseUrl);
    return request.baseUrl.isEmpty();
}
}

juce::StringArray buildCopilotSuperviseArguments (const CopilotRequest& request)
{
    bool openai = false;
    if (! isValidProviderRequest (request, openai))
        return {};

    // The state path is the one free-form value: one argv element, so spaces are
    // fine (ChildProcess quotes it), but a quote or control character is not,
    // and neither is a trailing backslash (it would escape the closing quote).
    const auto state = request.statePath.getFullPathName();
    if (state.isEmpty() || state.endsWithChar ('\\'))
        return {};
    for (auto p = state.getCharPointer(); ! p.isEmpty(); ++p)
    {
        const auto c = *p;
        if (c < 32 || c == 127 || c == '"' || (c >= 0x80 && c < 0xA0) || c == 0x2028 || c == 0x2029)
            return {};
    }

    juce::StringArray args;
    args.add (request.executable.getFullPathName());
    args.add (request.sessionLog.getFullPathName());
    args.add ("--supervise");
    args.add ("--state=" + state);
    args.add ("--json");
    args.add ("--low-priority");
    args.add ("--credentials-only");   // the sidecar must ignore API keys from the environment
    args.add ("--provider=" + request.provider);
    if (request.model.isNotEmpty())
        args.add ("--model=" + request.model);
    if (openai)
        args.add ("--base-url=" + request.baseUrl);
    args.add ("--timeout=" + juce::String (kSuperviseRequestTimeoutS));
    args.add ("--deadline-s=" + juce::String (kSuperviseDeadlineS));
    return args;
}

juce::StringArray buildCopilotArguments (const CopilotRequest& request)
{
    if (request.supervise)
        return buildCopilotSuperviseArguments (request);

    juce::StringArray args;
    args.add (request.executable.getFullPathName());
    args.add (request.sessionLog.getFullPathName());

    if (request.question.isEmpty())
    {
        args.add ("--json");
        args.add ("--low-priority");
        return args;
    }

    const auto question = sanitiseCopilotQuestion (request.question);
    const bool openai = request.provider == "openai_compatible";
    if (question.isEmpty() || ! (openai || request.provider == "anthropic"))
        return {};

    if (request.model.isNotEmpty() && ! isValidCopilotModel (request.model))
        return {};

    if (openai)
    {
        if (request.model.isEmpty() || ! isValidCopilotBaseUrl (request.baseUrl))
            return {};
    }
    else if (request.baseUrl.isNotEmpty())
        return {};

    // Value-carrying flags are ONE argv element in "=" form: a question that
    // starts with "-" (e.g. "-3 dB ...") must never be read as a flag.
    args.add ("--ask=" + question);
    args.add ("--json");
    args.add ("--low-priority");
    args.add ("--credentials-only");   // the sidecar must ignore API keys from the environment
    args.add ("--provider=" + request.provider);
    if (request.model.isNotEmpty())
        args.add ("--model=" + request.model);
    if (openai)
        args.add ("--base-url=" + request.baseUrl);
    args.add ("--timeout=100");
    return args;
}

juce::File defaultCopilotExecutable()
{
    return juce::File::getSpecialLocation (juce::File::currentExecutableFile)
        .getParentDirectory()
        .getChildFile ("copilot")
        .getChildFile ("HandsFreeCopilot")
        .getChildFile ("HandsFreeCopilot.exe");
}

//==============================================================================
void CopilotCancelToken::cancel()
{
    {
        std::lock_guard<std::mutex> lock (mutex_);
        cancelled_ = true;
    }
    cv_.notify_all();
}

bool CopilotCancelToken::isCancelled() const
{
    std::lock_guard<std::mutex> lock (mutex_);
    return cancelled_;
}

bool CopilotCancelToken::waitFor (int timeoutMs, const std::function<bool()>& stopEarly)
{
    std::unique_lock<std::mutex> lock (mutex_);
    cv_.wait_for (lock, std::chrono::milliseconds (juce::jmax (0, timeoutMs)),
                  [&] { return cancelled_ || (stopEarly && stopEarly()); });
    return cancelled_;
}

void CopilotCancelToken::notify()
{
    { std::lock_guard<std::mutex> lock (mutex_); } // orders against a waiter's predicate check
    cv_.notify_all();
}

//==============================================================================
CopilotRunResult ChildProcessBackend::run (const CopilotRequest& request, CopilotCancelToken& cancel)
{
    CopilotRunResult result;

    if (! request.executable.existsAsFile())
    {
        result.status = CopilotRunResult::Status::sidecarMissing;
        return result;
    }

    // Cancelled before the child even exists: do not spawn it.
    if (cancel.isCancelled())
    {
        result.status = CopilotRunResult::Status::failed;
        return result;
    }

    // One StringArray element per argument: the paths contain spaces, and
    // ChildProcess quotes each element itself.
    const auto args = buildCopilotArguments (request);
    if (args.isEmpty())
    {
        // An invalid ask request is refused without starting a process.
        result.status = CopilotRunResult::Status::failed;
        result.exitCode = kCopilotInvalidRequestExitCode;
        return result;
    }

    juce::ChildProcess child;
    if (! child.start (args, juce::ChildProcess::wantStdOut))
    {
        result.status = CopilotRunResult::Status::failed;
        return result;
    }

    // Reading blocks until the child exits, so the timeout needs a watchdog
    // that kills the child from outside; the read then sees it gone and returns.
    std::atomic<bool> timedOut { false };
    std::atomic<bool> cancelled { false };
    std::atomic<bool> finished { false };

    std::thread watchdog ([&]
    {
        // A token cancelled before this point is seen at once: it is sticky.
        const bool wasCancelled = cancel.waitFor (juce::jmax (1, request.timeoutMs),
                                                  [&] { return finished.load(); });
        if (! finished)
        {
            cancelled = wasCancelled;
            timedOut = ! wasCancelled;
            child.kill();
        }
    });

    juce::MemoryOutputStream collected;
    char buffer[4096];
    bool tooLarge = false;
    for (;;)
    {
        const int n = child.readProcessOutput (buffer, (int) sizeof (buffer));
        if (n <= 0)
            break;
        collected.write (buffer, (size_t) n);
        if (collected.getDataSize() > kMaxOutputBytes)
        {
            tooLarge = true;
            child.kill();
            break;
        }
    }

    finished = true;
    cancel.notify();
    watchdog.join();

    child.waitForProcessToFinish (2000);

    result.exitCode = (int) child.getExitCode();
    result.stdoutText = juce::String::fromUTF8 ((const char*) collected.getData(),
                                                (int) collected.getDataSize());

    if (timedOut)
        result.status = CopilotRunResult::Status::timedOut;
    else if (cancelled || tooLarge || result.exitCode != 0)
        result.status = CopilotRunResult::Status::failed;
    else
        result.status = CopilotRunResult::Status::ok;

    return result;
}

//==============================================================================
class SidecarRunner::Worker : public juce::Thread
{
public:
    Worker (CopilotBackend& backend, Poster& poster, std::shared_ptr<Shared> shared)
        : juce::Thread ("CopilotSidecarRunner"), backend_ (backend), poster_ (poster),
          shared_ (std::move (shared))
    {
        startThread();
    }

    void submit (CopilotRequest request, std::function<void (CopilotRunResult)> onDone,
                 juce::uint64 generation, std::shared_ptr<CopilotCancelToken> token)
    {
        {
            const juce::ScopedLock lock (lock_);
            request_ = std::move (request);
            onDone_ = std::move (onDone);
            generation_ = generation;
            token_ = std::move (token);
            pending_ = true;
        }
        notify();
    }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            wait (-1); // woken by notify(), including the one that follows signalThreadShouldExit()

            CopilotRequest request;
            std::function<void (CopilotRunResult)> onDone;
            juce::uint64 generation = 0;
            std::shared_ptr<CopilotCancelToken> token;
            {
                const juce::ScopedLock lock (lock_);
                if (! pending_)
                    continue;
                pending_ = false;
                request = std::move (request_);
                onDone = std::move (onDone_);
                generation = generation_;
                token = std::move (token_);
            }

            if (threadShouldExit() || shared_->generation.load() != generation)
            {
                shared_->busy = false;
                continue;
            }

            auto result = backend_.run (request, *token);
            shared_->busy = false;

            if (threadShouldExit())
                return;

            poster_ ([shared = shared_, generation, onDone = std::move (onDone),
                      result = std::move (result)]() mutable
            {
                if (! shared->dead.load() && shared->generation.load() == generation && onDone)
                    onDone (std::move (result));
            });
        }
    }

    CopilotBackend& backend_;
    Poster& poster_;
    std::shared_ptr<Shared> shared_;

    juce::CriticalSection lock_;
    CopilotRequest request_;
    std::function<void (CopilotRunResult)> onDone_;
    juce::uint64 generation_ = 0;
    std::shared_ptr<CopilotCancelToken> token_;
    bool pending_ = false;
};

//==============================================================================
SidecarRunner::SidecarRunner (std::unique_ptr<CopilotBackend> backend, Poster poster)
    : backend_ (std::move (backend)), poster_ (std::move (poster))
{
    jassert (backend_ != nullptr);

    if (! poster_)
        poster_ = [] (std::function<void()> fn) { juce::MessageManager::callAsync (std::move (fn)); };

    worker_ = std::make_unique<Worker> (*backend_, poster_, shared_);
}

SidecarRunner::~SidecarRunner()
{
    // Order matters: mark dead first so any queued delivery is dropped, cancel
    // the run in flight (sticky, so even a run() not yet entered sees it), then
    // stop the thread with a bounded wait.
    shared_->dead = true;
    cancelCurrent();
    worker_->signalThreadShouldExit();
    worker_->notify();
    worker_->stopThread (kStopThreadTimeoutMs);
}

bool SidecarRunner::request (CopilotRequest req, std::function<void (CopilotRunResult)> onDone)
{
    bool expected = false;
    if (! shared_->busy.compare_exchange_strong (expected, true))
        return false;

    auto token = std::make_shared<CopilotCancelToken>();
    juce::uint64 generation = 0;
    {
        std::lock_guard<std::mutex> lock (shared_->tokenMutex);
        generation = ++shared_->generation;
        shared_->token = token;
    }
    worker_->submit (std::move (req), std::move (onDone), generation, std::move (token));
    return true;
}

void SidecarRunner::cancel()
{
    cancelCurrent();
}

void SidecarRunner::cancelCurrent()
{
    std::shared_ptr<CopilotCancelToken> token;
    {
        std::lock_guard<std::mutex> lock (shared_->tokenMutex);
        ++shared_->generation;
        token = shared_->token;
    }
    if (token != nullptr)
        token->cancel();
}

bool SidecarRunner::isBusy() const noexcept
{
    return shared_->busy.load();
}
