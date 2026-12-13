# Normal maps for Jedi Outcast textures (CHORD)

Test normal maps for the game's textures, estimated from the colour texture by
[CHORD](https://github.com/ubisoft/ubisoft-laforge-chord) (Ubisoft La Forge,
SIGGRAPH Asia 2025). CHORD also writes basecolor, roughness and metalness; only
the normal map is exported.

The model and its outputs fall under the Ubisoft Machine Learning License
(research only, copyleft): for testing, not for shipping.

## Output

`install/JediOutcast/base/textures/<folder>/<texture>_n.png`, next to the
loose texture (`install/` is not in git).

- Tangent space, **DirectX convention**: R = +X (right), G = +Y (**down** the
  image), B = +Z (out of the surface). A renderer that expects OpenGL normal
  maps flips G (`G' = 1 - G`). Checked on the kejim textures by relighting the
  normal map from the top left, the way the textures are painted. The DirectX
  reading matches the texture's shading (correlation 0.48 and 0.63). The OpenGL
  reading does not (about -0.06).
- Same size as the source texture. Alpha is dropped.
- Textures that are not surfaces (`*glow`, masks, `alpha`) get meaningless
  normals. Textures under 32 px are skipped.

## Setup (once, outside the repository: the venv is several GB)

```
set CHORD=C:\Users\<you>\chord
git clone --depth 1 https://github.com/ubisoft/ubisoft-laforge-chord %CHORD%\repo
uv venv --python 3.12 %CHORD%\.venv
uv pip install --python %CHORD%\.venv\Scripts\python.exe torch torchvision --index-url https://download.pytorch.org/whl/cu128
uv pip install --python %CHORD%\.venv\Scripts\python.exe -r %CHORD%\repo\requirements.txt
```

The weights are gated. First accept the terms at
https://huggingface.co/Ubisoft/ubisoft-laforge-chord. Then run
`%CHORD%\.venv\Scripts\hf.exe auth login` with a read token.

CHORD's code loads the Stable Diffusion 2.1 configs from
`RedbeardNZ/stable-diffusion-2-1-base`. That repository is gone from the hub.
Fetch the configs (no weights) from a mirror instead. `run_chord.py` points CHORD at them:

```
%CHORD%\.venv\Scripts\hf.exe download sd2-community/stable-diffusion-2-1-base --local-dir %CHORD%\sd21-base --include "unet/config.json" "vae/config.json" "text_encoder/config.json" "tokenizer/*" "scheduler/*" "model_index.json"
```

Pass `--local-dir`. Without it, the download into the hub cache fails on
Windows without Developer Mode: WinError 1314, the cache needs symlinks.

## Run

```
set PY=%CHORD%\.venv\Scripts\python.exe
%PY% -I extract_jo.py C:\jk\install\JediOutcast\base %CHORD%\in\kejim textures/kejim/
%PY% -I run_chord.py %CHORD% %CHORD%\in\kejim %CHORD%\out\kejim
%PY% -I export_normals.py %CHORD%\out\kejim C:\jk\install\JediOutcast\base
```

`extract_jo.py` takes any number of path prefixes, for example
`textures/kejim/ textures/bespin/`.

The current set covers every folder under `textures/` except `skies/`, `system/`
and `flares/`: 1549 textures, 1533 normal maps (16 are under 32 px). The run
took 37 minutes. Character and weapon textures (`models/`) are not included.

`run_chord.py` resumes: a texture whose output folder already has `normal.png`
is not run again.

Speed: on an RTX 3070 Laptop (8 GB), at `--res 512`, one texture takes 1.5–4 s
and peaks at 3.8 GB VRAM. All 270 kejim textures took 9 minutes.

At CHORD's default of 1024 the model does not fit next to the desktop.
The driver spills into system memory and one texture takes minutes.
Normals at 512 and 768 differ from 1024 by 2–3° on average. 236 of the 271
kejim textures are no larger than 512 px.
