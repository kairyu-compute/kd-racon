#!/usr/bin/env python3
"""Differential parity, SIMD verification, BGZF/libdeflate I/O, and budget checks for kd-racon."""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import os
import platform
import random
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def write_bgzf(raw: bytes, dst: Path, block_size: int = 60000) -> None:
    """Write RFC 1952 + BGZF (BC subfield) compressed file using stdlib zlib."""
    out = bytearray()
    for off in range(0, len(raw), block_size):
        chunk = raw[off : off + block_size]
        comp = zlib.compressobj(6, zlib.DEFLATED, -15)
        cdata = comp.compress(chunk) + comp.flush()
        crc = zlib.crc32(chunk) & 0xFFFFFFFF
        bsize = 18 + len(cdata) + 8 - 1
        hdr = struct.pack(
            "<BBBBIBBHBBHH",
            0x1F, 0x8B, 0x08, 0x04, 0, 0, 0xFF, 6,
            ord("B"), ord("C"), 2, bsize,
        )
        trl = struct.pack("<II", crc, len(chunk) & 0xFFFFFFFF)
        out.extend(hdr)
        out.extend(cdata)
        out.extend(trl)
    # Standard 28-byte BGZF empty EOF block
    eof_comp = zlib.compressobj(6, zlib.DEFLATED, -15)
    eof_cdata = eof_comp.compress(b"") + eof_comp.flush()
    eof_bsize = 18 + len(eof_cdata) + 8 - 1
    out.extend(struct.pack(
        "<BBBBIBBHBBHH",
        0x1F, 0x8B, 0x08, 0x04, 0, 0, 0xFF, 6,
        ord("B"), ord("C"), 2, eof_bsize,
    ))
    out.extend(eof_cdata)
    out.extend(struct.pack("<II", 0, 0))
    dst.write_bytes(bytes(out))


def run_cmd(cmd: list[str], env_extra: dict[str, str] | None = None) -> bytes:
    env = os.environ.copy()
    if env_extra:
        env.update(env_extra)
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    if proc.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={proc.returncode}): {' '.join(cmd)}\n"
            f"STDERR:\n{proc.stderr.decode('utf-8', errors='replace')}"
        )
    return proc.stdout


def assert_equal(label: str, stock_out: bytes, kd_out: bytes) -> None:
    if stock_out != kd_out:
        raise AssertionError(
            f"Parity mismatch in {label}: stock={len(stock_out)}B ({sha256_bytes(stock_out)[:12]}) "
            f"!= kd-racon={len(kd_out)}B ({sha256_bytes(kd_out)[:12]})"
        )
    print(f"[PASS] {label}: 0 byte diffs ({len(kd_out)} bytes, sha256={sha256_bytes(kd_out)[:12]})")


def generate_synthetic_polishing_fixture(tmp: Path) -> tuple[Path, Path, Path, str]:
    """Create a deterministic 12 kb truth genome, mutated draft (1% errors), and 18x reads + SAM."""
    rng = random.Random(20261130)
    bases = "ACGT"
    truth = "".join(rng.choice(bases) for _ in range(12000))

    # Introduce deterministic substitutions and small indels into draft
    draft_list = list(truth)
    for pos in range(250, len(draft_list) - 250, 300):
        orig = draft_list[pos]
        draft_list[pos] = bases[(bases.index(orig) + 1) % 4]
    draft = "".join(draft_list)

    draft_fa = tmp / "synth_draft.fa"
    draft_fa.write_text(f">contig_1\n{draft}\n", encoding="utf-8")

    reads_fq = tmp / "synth_reads.fastq"
    sam_file = tmp / "synth_overlaps.sam"
    read_len = 1500
    step = 80
    with reads_fq.open("w", encoding="utf-8") as fq, sam_file.open("w", encoding="utf-8") as sam:
        sam.write("@HD\tVN:1.6\n")
        sam.write(f"@SQ\tSN:contig_1\tLN:{len(draft)}\n")
        rid = 0
        starts = [0] * 4 + list(range(0, len(truth) - read_len + 1, step)) + [len(truth) - read_len] * 4
        for start in starts:
            for _rep in range(2):
                sub = list(truth[start : start + read_len])
                # 0.5% random read sequencing noise
                for _ in range(7):
                    p = rng.randrange(read_len)
                    sub[p] = bases[(bases.index(sub[p]) + 1) % 4]
                seq = "".join(sub)
                qual = "I" * read_len
                rname = f"read_{rid}"
                fq.write(f"@{rname}\n{seq}\n+\n{qual}\n")
                sam.write(
                    f"{rname}\t0\tcontig_1\t{start + 1}\t60\t{read_len}M\t*\t0\t0\t{seq}\t{qual}\n"
                )
                rid += 1
    return reads_fq, sam_file, draft_fa, truth


def main() -> int:
    parser = argparse.ArgumentParser(description="Differential parity suite for kd-racon vs stock racon 1.5.0")
    parser.add_argument("--stock", required=True, type=Path)
    parser.add_argument("--kd-racon", required=True, type=Path)
    parser.add_argument("--test-data", type=Path, default=Path(__file__).resolve().parent.parent / "test/data")
    parser.add_argument("--require-libdeflate", action="store_true")
    args = parser.parse_args()

    stock = str(args.stock.resolve())
    kd = str(args.kd_racon.resolve())
    td = args.test_data.resolve()

    # 1. Verify --doctor JSON and active SIMD backend
    doc_raw = run_cmd([kd, "--doctor", "--json", "--memory-budget", "512M"])
    doc = json.loads(doc_raw.decode("utf-8"))
    mach = platform.machine().lower()
    if mach in {"arm64", "aarch64"}:
        assert doc["spoa_simd_backend"] == "NEON", f"Expected NEON SIMD on ARM64, got {doc['spoa_simd_backend']}"
    elif mach in {"x86_64", "amd64"}:
        assert doc["spoa_simd_backend"] in {"SSE4.1", "AVX2"}, f"Expected SSE4.1/AVX2 on x86_64, got {doc['spoa_simd_backend']}"
    if args.require_libdeflate:
        assert doc["libdeflate_compiled"] is True and doc["libdeflate_active"] is True, f"libdeflate inactive: {doc}"
    print(f"[PASS] --doctor verified: arch={doc['arch']}, simd={doc['spoa_simd_backend']}, libdeflate={doc['libdeflate_active']}")

    # 2. Upstream test/data FASTQ.gz + PAF.gz contig polishing
    reads_fq_gz = str(td / "sample_reads.fastq.gz")
    overlaps_paf_gz = str(td / "sample_overlaps.paf.gz")
    layout_fa_gz = str(td / "sample_layout.fasta.gz")
    stock_paf = run_cmd([stock, "-t", "4", reads_fq_gz, overlaps_paf_gz, layout_fa_gz])
    kd_paf = run_cmd([kd, "-t", "4", reads_fq_gz, overlaps_paf_gz, layout_fa_gz])
    assert_equal("upstream FASTQ.gz + PAF.gz (-t 4)", stock_paf, kd_paf)

    # 3. Upstream FASTA.gz + SAM.gz with -u and --no-trimming
    reads_fa_gz = str(td / "sample_reads.fasta.gz")
    overlaps_sam_gz = str(td / "sample_overlaps.sam.gz")
    stock_sam = run_cmd([stock, "-t", "4", "-u", "--no-trimming", reads_fa_gz, overlaps_sam_gz, layout_fa_gz])
    kd_sam = run_cmd([kd, "-t", "4", "-u", "--no-trimming", reads_fa_gz, overlaps_sam_gz, layout_fa_gz])
    assert_equal("upstream FASTA.gz + SAM.gz (-u --no-trimming)", stock_sam, kd_sam)

    # 4. Custom scoring & window size
    stock_custom = run_cmd([stock, "-t", "4", "-w", "400", "-m", "5", "-x", "-4", "-g", "-6", reads_fq_gz, overlaps_paf_gz, layout_fa_gz])
    kd_custom = run_cmd([kd, "-t", "4", "-w", "400", "-m", "5", "-x", "-4", "-g", "-6", reads_fq_gz, overlaps_paf_gz, layout_fa_gz])
    assert_equal("custom scoring (-w 400 -m 5 -x -4 -g -6)", stock_custom, kd_custom)

    # 5. Escape hatches: KD_RACON_FORCE_SISD=1 and KD_RACON_FORCE_ZLIB=1
    kd_sisd = run_cmd([kd, "-t", "4", reads_fq_gz, overlaps_paf_gz, layout_fa_gz], {"KD_RACON_FORCE_SISD": "1"})
    assert_equal("KD_RACON_FORCE_SISD=1 escape hatch", stock_paf, kd_sisd)

    kd_zlib = run_cmd([kd, "-t", "4", reads_fq_gz, overlaps_paf_gz, layout_fa_gz], {"KD_RACON_FORCE_ZLIB": "1"})
    assert_equal("KD_RACON_FORCE_ZLIB=1 escape hatch", stock_paf, kd_zlib)

    # 6. Advisory --memory-budget lossless parity
    for budget in ("256M", "2G", "auto"):
        kd_mb = run_cmd([kd, "-t", "4", "--memory-budget", budget, reads_fq_gz, overlaps_paf_gz, layout_fa_gz])
        assert_equal(f"--memory-budget {budget}", stock_paf, kd_mb)

    # 7. Plain uncompressed and BGZF-compressed inputs + synthetic polishing accuracy
    with tempfile.TemporaryDirectory() as tmp_str:
        tmp = Path(tmp_str)
        raw_reads = gzip.decompress(Path(reads_fq_gz).read_bytes())
        raw_paf = gzip.decompress(Path(overlaps_paf_gz).read_bytes())
        raw_layout = gzip.decompress(Path(layout_fa_gz).read_bytes())

        plain_reads = tmp / "reads.fastq"
        plain_paf = tmp / "overlaps.paf"
        plain_layout = tmp / "layout.fasta"
        plain_reads.write_bytes(raw_reads)
        plain_paf.write_bytes(raw_paf)
        plain_layout.write_bytes(raw_layout)
        kd_plain = run_cmd([kd, "-t", "4", str(plain_reads), str(plain_paf), str(plain_layout)])
        assert_equal("plain uncompressed FASTQ + PAF + FASTA", stock_paf, kd_plain)

        bgzf_reads = tmp / "reads.bgzf.fastq.gz"
        bgzf_paf = tmp / "overlaps.bgzf.paf.gz"
        bgzf_layout = tmp / "layout.bgzf.fasta.gz"
        write_bgzf(raw_reads, bgzf_reads)
        write_bgzf(raw_paf, bgzf_paf)
        write_bgzf(raw_layout, bgzf_layout)
        kd_bgzf = run_cmd([kd, "-t", "4", str(bgzf_reads), str(bgzf_paf), str(bgzf_layout)])
        assert_equal("BGZF-compressed FASTQ + PAF + FASTA (libdeflate streaming)", stock_paf, kd_bgzf)

        # Synthetic planted-error polishing accuracy + parity
        s_reads, s_sam, s_draft, truth = generate_synthetic_polishing_fixture(tmp)
        st_syn = run_cmd([stock, "-t", "4", "--no-trimming", str(s_reads), str(s_sam), str(s_draft)])
        kd_syn = run_cmd([kd, "-t", "4", "--no-trimming", str(s_reads), str(s_sam), str(s_draft)])
        assert_equal("synthetic 12 kb planted-error polishing", st_syn, kd_syn)

        polished_lines = [ln for ln in kd_syn.decode("utf-8").splitlines() if not ln.startswith(">")]
        polished_seq = "".join(polished_lines)
        assert polished_seq == truth, f"Expected exact 12 kb truth recovery, len={len(polished_seq)} vs {len(truth)}"
        print(f"[PASS] synthetic 12 kb consensus recovered 100.0% of planted SNP sites ({len(polished_seq)} bp)")

    print("All kd-racon differential parity and SIMD checks passed with 0 diffs.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
