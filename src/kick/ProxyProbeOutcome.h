#pragma once

// The neutral, protocol-owned result of one proxied reachability probe
// (05-09, POLH-02 / D5-26).
//
// This header deliberately includes NOTHING: no Qt, no app types. `src/kick/`
// produces it, `src/app/ProxyController` consumes it, and the app-owned
// ProxyProbeResult is a one-field mapping of it. That keeps the protocol layer
// free of any app-policy include (Plan 10's rule: no kick -> app include).
//
// `httpStatus` is the received HTTP status code from the probe request. It is
// authoritative only when positive: a probe that receives a 403 or 500 is
// still Reachable with that status, while a probe that receives no response at
// all has status 0 and one of the failure reasons below.

namespace whisper::kick {

enum class ProxyProbeReason
{
    // The candidate proxy carried a request and a positive HTTP status came
    // back. Never produced without a received response.
    Reachable = 0,
    // The proxy challenged credentials and the supplied auth was refused.
    AuthFailure,
    // The proxy endpoint actively refused the connection.
    Refused,
    // The connection or SOCKS negotiation timed out.
    Timeout,
    // The proxy host name could not be resolved.
    HostNotFound,
    // The requested proxy capability/protocol is not supported.
    Unsupported,
    // Any other transport/proxy error. The fixed catch-all failure class.
    NetworkError,

    // --- App-policy completions -------------------------------------------
    // A transport adapter never produces the values below; they exist so the
    // single app-owned result can carry every outcome the controller can
    // complete with without a second result type or a bool-plus-string.
    // Validation refused the raw candidate before any probe ran.
    InvalidConfiguration,
    // The candidate probed successfully but the durable settings write failed.
    SaveFailed,
    // A newer save superseded this in-flight probe; nothing was applied.
    Superseded,
    // The validated configuration is the disabled/off state and was applied
    // as NoProxy without a probe.
    Disabled,
};

struct ProxyProbeOutcome
{
    ProxyProbeReason reason = ProxyProbeReason::NetworkError;
    int httpStatus = 0;
};

} // namespace whisper::kick
