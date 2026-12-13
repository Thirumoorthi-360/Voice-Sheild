# install_xtts.ps1 - install XTTS-v2 (coqui-tts) for the VoiceShield real-voice test, all on D:.
#   Python environment: D:\VoiceShield\cloning_tool\xtts-venv
#   pip cache:          D:\VoiceShield\cloning_tool\pip-cache
#   model files:        D:\VoiceShield\cloning_tool\tts_models (TTS_HOME), downloaded on first use
# CPU-only PyTorch (this laptop has no NVIDIA GPU).
# PyTorch is pinned to 2.8: from 2.9, coqui-tts needs torchcodec, which on Windows needs a
# shared FFmpeg build. coqui-tts 0.28 also imports "six" without listing it, so it is added.
# Run it as: .\install_xtts.ps1  (not with 2>&1: pip warnings on stderr would stop it)
$ErrorActionPreference = "Stop"
$root = "D:\VoiceShield\cloning_tool"
$env:PIP_CACHE_DIR = "$root\pip-cache"
$venv = "$root\xtts-venv"
if (-not (Test-Path "$venv\Scripts\python.exe")) { py -3.11 -m venv $venv }
$py = "$venv\Scripts\python.exe"
& $py -m pip install --upgrade pip
& $py -m pip install "torch==2.8.0" "torchaudio==2.8.0" --index-url https://download.pytorch.org/whl/cpu
if ($LASTEXITCODE) { throw "torch install failed" }
& $py -m pip install "coqui-tts==0.28.0" six
if ($LASTEXITCODE) { throw "coqui-tts install failed" }
& $py -m pip install "torch==2.8.0" "torchaudio==2.8.0" --index-url https://download.pytorch.org/whl/cpu
if ($LASTEXITCODE) { throw "torch pin failed" }
& $py -c "import torch, TTS; print('torch', torch.__version__, '| coqui-tts', TTS.__version__)"
