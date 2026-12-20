param(
    [string]$Provider = $null,
    [string]$BaseUrl = $null,
    [string]$Model = $null,
    [string]$ConfigPath = $null,
    [switch]$NoPrompt,
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
if (-not $ConfigPath) {
    $ConfigPath = Join-Path $root "ogk.llm.json"
}

# Provider selection. Environment values are used when parameters are omitted.
if (-not $Provider) { $Provider = $env:OGK_LLM_PROVIDER }
if (-not $Provider) { $Provider = "ollama" }
$providerLower = $Provider.ToLowerInvariant()

# Base URL defaults.
if (-not $BaseUrl) { $BaseUrl = $env:OGK_LLM_BASE_URL }
if (-not $BaseUrl) {
    switch ($providerLower) {
        "ollama" {
            $BaseUrl = $env:OGK_OLLAMA_BASE_URL
            if (-not $BaseUrl) { $BaseUrl = "http://localhost:11434" }
        }
        "strata", "cerebras" {
            $BaseUrl = $env:OGK_CEREBRAS_BASE_URL
            if (-not $BaseUrl) { $BaseUrl = "https://api.cerebras.ai/v1" }
        }
        default {
            $BaseUrl = $env:OGK_LLM_BASE_URL
            if (-not $BaseUrl) { $BaseUrl = "https://api.openai.com/v1" }
        }
    }
}

# Model defaults.
if (-not $Model) {
    $Model = $env:OGK_LLM_MODEL
    if (-not $Model) {
        switch ($providerLower) {
            "ollama" {
                $Model = $env:OGK_MODEL
                if (-not $Model) { $Model = "llama3.1" }
            }
            "strata", "cerebras" {
                $Model = $env:OGK_CEREBRAS_MODEL
                if (-not $Model) { $Model = "qwen4-35b-a3b-balanced" }
            }
            default { $Model = "gpt-4o-mini" }
        }
    }
}

# One-time secret prompt for this PowerShell session only. The key is never
# written to disk or to the config file.
$requiresKey = $providerLower -ne "ollama"
$hasKey = $env:OGK_LLM_API_KEY -or $env:OGK_CEREBRAS_API_KEY -or $env:OPENAI_API_KEY

if ($requiresKey -and -not $hasKey -and -not $NoPrompt) {
    Write-Host "Enter API key for $Provider (input hidden):" -NoNewline
    $secureKey = Read-Host -AsSecureString
    $bstr = [System.Runtime.InteropServices.Marshal]::SecureStringToBSTR($secureKey)
    try {
        $key = [System.Runtime.InteropServices.Marshal]::PtrToStringAuto($bstr)
    }
    finally {
        [System.Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr)
    }
    if (-not $key) {
        Write-Error "An API key is required for provider $Provider."
        exit 2
    }
    $env:OGK_LLM_API_KEY = $key
}
elseif ($requiresKey -and -not $hasKey) {
    Write-Warning "No API key is set; remote provider calls may fail."
}

# Non-secret configuration only. API keys must stay in environment variables.
$temperature = if ($env:OGK_LLM_TEMPERATURE) { [double]$env:OGK_LLM_TEMPERATURE } else { 0.0 }
$maxTokens = if ($env:OGK_LLM_MAX_TOKENS) { [int]$env:OGK_LLM_MAX_TOKENS } else { 32 }
$timeoutSeconds = if ($env:OGK_LLM_TIMEOUT_SECONDS) { [int]$env:OGK_LLM_TIMEOUT_SECONDS } else { 30 }
$connectTimeoutSeconds = if ($env:OGK_LLM_CONNECT_TIMEOUT_SECONDS) { [int]$env:OGK_LLM_CONNECT_TIMEOUT_SECONDS } else { 10 }
$responseLimitBytes = if ($env:OGK_LLM_RESPONSE_LIMIT_BYTES) { [int64]$env:OGK_LLM_RESPONSE_LIMIT_BYTES } else { 16777216 }

$config = @{
    provider = $providerLower
    base_url = $BaseUrl
    model = $Model
    temperature = $temperature
    max_tokens = $maxTokens
    timeout_seconds = $timeoutSeconds
    connect_timeout_seconds = $connectTimeoutSeconds
    response_limit_bytes = $responseLimitBytes
    api_key_required = $requiresKey
} | ConvertTo-Json -Depth 5

Set-Content -Path $ConfigPath -Encoding utf8NoBOM -Value $config

# Export session-scoped values. Dot-source this script (`. script.ps1`) to keep
# them in the current shell after it returns.
$env:OGK_LLM_CONFIG = $ConfigPath
$env:OGK_LLM_PROVIDER = $providerLower
$env:OGK_LLM_BASE_URL = $BaseUrl
$env:OGK_LLM_MODEL = $Model

Write-Host "LLM configuration written to $ConfigPath (non-secret only)."
Write-Host "Provider: $providerLower"
Write-Host "Base URL: $BaseUrl"
Write-Host "Model: $Model"
Write-Host "API key required: $requiresKey"

if ($DryRun) {
    if ($MyInvocation.InvocationName -eq '.') { return 0 } else { exit 0 }
}

# Build the standalone probe if it is missing, then run it against the
# configured backend. This is independent of the benchmark suite.
$probe = Join-Path $root "build\ogk_llm_probe.exe"
$cmake = if (Get-Command cmake -ErrorAction SilentlyContinue) { "cmake" } else { "C:\Program Files\CMake\bin\cmake.exe" }

if (-not (Test-Path "$root\build\CMakeCache.txt")) {
    Write-Host "Configuring CMake build directory..."
    & $cmake -S $root -B "$root\build" -DOGK_BUILD_EXAMPLES=ON
    if ($LASTEXITCODE -ne 0) {
        if ($MyInvocation.InvocationName -eq '.') { return $LASTEXITCODE } else { exit $LASTEXITCODE }
    }
}

Write-Host "Building ogk_llm_probe..."
& $cmake --build "$root\build" --target ogk_llm_probe
if ($LASTEXITCODE -ne 0) {
    if ($MyInvocation.InvocationName -eq '.') { return $LASTEXITCODE } else { exit $LASTEXITCODE }
}

Write-Host "Running LLM connectivity probe against $providerLower ..."
$probeArgs = @("--config", $ConfigPath, "--json")
if ($Provider) { $probeArgs += @("--provider", $providerLower) }
if ($BaseUrl) { $probeArgs += @("--base-url", $BaseUrl) }
if ($Model) { $probeArgs += @("--model", $Model) }

& $probe @probeArgs
$exitCode = $LASTEXITCODE
Write-Host "Probe exit code: $exitCode"

if ($MyInvocation.InvocationName -eq '.') { return $exitCode } else { exit $exitCode }