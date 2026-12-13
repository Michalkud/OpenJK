"""CHORD (Ubisoft La Forge) over a folder of textures; see README.md.

Unlike CHORD's own test.py: skips textures smaller than --min-size (torchvision
cannot antialias 1024 -> 8x8), resumes (skips images whose output folder already
has normal.png), keeps going when one image fails, runs at --res (512 by default:
at 1024 the model does not fit in 8 GB and Windows spills it into system memory,
minutes per image) and prints time and peak VRAM per image.

usage:
  python run_chord.py <chord dir> <in dir> <out dir> [--res 512] [--limit N]
<chord dir> holds repo/ (the CHORD clone) and sd21-base/ (Stable Diffusion 2.1
base configs and tokenizer; CHORD's checkpoint carries all the weights).
"""
import os, sys, time, traceback
from pathlib import Path

import typer


def main(chord_dir: str, input_dir: str, output_dir: str,
         res: int = 512, min_size: int = 32, limit: int = 0):
    chord_dir = Path(chord_dir).resolve()
    sys.path.insert(0, str(chord_dir / "repo"))
    import torch
    from torchvision.transforms import v2
    from omegaconf import OmegaConf
    from huggingface_hub import hf_hub_download
    from chord import ChordModel
    from chord.io import read_image, save_maps, load_torch_file

    config = OmegaConf.load(chord_dir / "repo" / "config" / "chord.yaml")
    # the SD 2.1 repo CHORD names was deleted from the hub: use the local configs
    config.model.stable_diffusion.hf_key = str(chord_dir / "sd21-base")
    dev = torch.device("cuda")
    model = ChordModel(config)
    ckpt = hf_hub_download(repo_id="Ubisoft/ubisoft-laforge-chord", filename="chord_v1.safetensors")
    model.load_state_dict(load_torch_file(ckpt))
    model.eval().to(dev)

    files = sorted(p for p in Path(input_dir).rglob("*") if p.suffix.lower() in (".png", ".jpg", ".jpeg"))
    if limit:
        files = files[:limit]
    os.makedirs(output_dir, exist_ok=True)
    done = skipped = failed = 0
    t_all = time.time()
    for i, f in enumerate(files, 1):
        out = os.path.join(output_dir, f.stem)
        if os.path.exists(os.path.join(out, "normal.png")):
            continue
        try:
            img = read_image(str(f)).to(dev)
            h, w = img.shape[-2:]
            if min(h, w) < min_size:
                skipped += 1
                print(f"[{i}/{len(files)}] skip {f.name} {w}x{h}", flush=True)
                continue
            torch.cuda.reset_peak_memory_stats()
            t = time.time()
            x = v2.Resize(size=(res, res), antialias=True)(img).unsqueeze(0)
            with torch.no_grad(), torch.autocast(device_type="cuda"):
                maps = model(x)
            maps = {k: v2.Resize(size=(h, w), antialias=True)(v) for k, v in maps.items()}
            maps["input"] = img
            save_maps(out, maps)
            done += 1
            print(f"[{i}/{len(files)}] {f.name} {w}x{h} {time.time()-t:.1f}s "
                  f"peak {torch.cuda.max_memory_allocated()/2**20:.0f} MiB "
                  f"(reserved {torch.cuda.max_memory_reserved()/2**20:.0f})", flush=True)
        except Exception:
            failed += 1
            print(f"[{i}/{len(files)}] FAILED {f.name}\n{traceback.format_exc()}", flush=True)
        finally:
            torch.cuda.empty_cache()
    print(f"done {done}, skipped {skipped}, failed {failed}, {time.time()-t_all:.0f}s", flush=True)


if __name__ == "__main__":
    typer.run(main)
