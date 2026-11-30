#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <getopt.h>

#include <string>
#include <vector>

#include "sequence.hpp"
#include "polisher.hpp"
#include "kd_budget.hpp"
#ifdef CUDA_ENABLED
#include "cuda/cudapolisher.hpp"
#endif

static const int32_t OPT_MEMORY_BUDGET = 10002;
static const int32_t OPT_DOCTOR = 10003;
static const int32_t OPT_JSON = 10004;

#ifdef CUDA_ENABLED
static const int32_t CUDAALIGNER_INPUT_CODE = 10000;
static const int32_t CUDAALIGNER_BAND_WIDTH_INPUT_CODE = 10001;
#endif

static struct option options[] = {
    {"include-unpolished", no_argument, 0, 'u'},
    {"fragment-correction", no_argument, 0, 'f'},
    {"window-length", required_argument, 0, 'w'},
    {"quality-threshold", required_argument, 0, 'q'},
    {"error-threshold", required_argument, 0, 'e'},
    {"no-trimming", no_argument, 0, 'T'},
    {"match", required_argument, 0, 'm'},
    {"mismatch", required_argument, 0, 'x'},
    {"gap", required_argument, 0, 'g'},
    {"threads", required_argument, 0, 't'},
    {"memory-budget", required_argument, 0, OPT_MEMORY_BUDGET},
    {"doctor", no_argument, 0, OPT_DOCTOR},
    {"json", no_argument, 0, OPT_JSON},
    {"version", no_argument, 0, 'v'},
    {"help", no_argument, 0, 'h'},
#ifdef CUDA_ENABLED
    {"cudapoa-batches", optional_argument, 0, 'c'},
    {"cuda-banded-alignment", no_argument, 0, 'b'},
    {"cudaaligner-batches", required_argument, 0, CUDAALIGNER_INPUT_CODE},
    {"cudaaligner-band-width", required_argument, 0, CUDAALIGNER_BAND_WIDTH_INPUT_CODE},
#endif
    {0, 0, 0, 0}
};

void help();

int main(int argc, char** argv) {

    std::vector<std::string> input_paths;

    uint32_t window_length = 500;
    bool window_explicit = false;
    double quality_threshold = 10.0;
    double error_threshold = 0.3;
    bool trim = true;

    int8_t match = 3;
    int8_t mismatch = -5;
    int8_t gap = -4;
    uint32_t type = 0;

    bool drop_unpolished_sequences = true;
    uint32_t num_threads = 1;

    std::string memory_budget_raw;
    bool run_doctor = false;
    bool doctor_json = false;

    uint32_t cudapoa_batches = 0;
    uint32_t cudaaligner_batches = 0;
    uint32_t cudaaligner_band_width = 0;
    bool cuda_banded_alignment = false;

    std::string optstring = "ufw:q:e:Tm:x:g:t:vh";
#ifdef CUDA_ENABLED
    optstring += "bc::";
#endif

    int32_t argument;
    while ((argument = getopt_long(argc, argv, optstring.c_str(), options, nullptr)) != -1) {
        switch (argument) {
            case 'u':
                drop_unpolished_sequences = false;
                break;
            case 'f':
                type = 1;
                break;
            case 'w':
                window_length = atoi(optarg);
                window_explicit = true;
                break;
            case 'q':
                quality_threshold = atof(optarg);
                break;
            case 'e':
                error_threshold = atof(optarg);
                break;
            case 'T':
                trim = false;
                break;
            case 'm':
                match = atoi(optarg);
                break;
            case 'x':
                mismatch = atoi(optarg);
                break;
            case 'g':
                gap = atoi(optarg);
                break;
            case 't':
                num_threads = atoi(optarg);
                break;
            case OPT_MEMORY_BUDGET:
                memory_budget_raw = optarg;
                break;
            case OPT_DOCTOR:
                run_doctor = true;
                break;
            case OPT_JSON:
                doctor_json = true;
                break;
            case 'v':
                printf("kd-racon 0.1.0rc1 (PointerPol; upstream racon %s; SPOA SIMD: %s)\n",
                       VERSION, spoa::ActiveSimdBackend());
                exit(0);
            case 'h':
                help();
                exit(0);
#ifdef CUDA_ENABLED
            case 'c':
                cudapoa_batches = 1;
                if (optarg == NULL && argv[optind] != NULL
                    && argv[optind][0] != '-') {
                    cudapoa_batches = atoi(argv[optind++]);
                }
                if (optarg != NULL) {
                    cudapoa_batches = atoi(optarg);
                }
                break;
            case 'b':
                cuda_banded_alignment = true;
                break;
            case CUDAALIGNER_INPUT_CODE:
                cudaaligner_batches = atoi(optarg);
                break;
            case CUDAALIGNER_BAND_WIDTH_INPUT_CODE:
                cudaaligner_band_width = atoi(optarg);
                break;
#endif
            default:
                exit(1);
        }
    }

    if (run_doctor) {
        auto host = racon::kd::CollectHostInfo();
        racon::kd::PrintDoctorReport(host, memory_budget_raw, doctor_json);
        return 0;
    }

    for (int32_t i = optind; i < argc; ++i) {
        input_paths.emplace_back(argv[i]);
    }

    if (input_paths.size() < 3) {
        fprintf(stderr, "[kd-racon::] error: missing input file(s)!\n");
        help();
        exit(1);
    }

    uint32_t chunk_size_bytes = 1024u * 1024u * 1024u;
    if (!memory_budget_raw.empty()) {
        auto host = racon::kd::CollectHostInfo();
        uint64_t budget_bytes = 0;
        if (!racon::kd::ParseMemoryBudgetBytes(memory_budget_raw, host, &budget_bytes)) {
            fprintf(stderr, "[kd-racon::budget] error: invalid --memory-budget '%s' (expected e.g. 512M, 2G, 4GiB, or auto)\n",
                    memory_budget_raw.c_str());
            exit(1);
        }
        auto plan = racon::kd::PlanMemoryBudget(
            budget_bytes, input_paths[0], input_paths[1], input_paths[2],
            num_threads, window_length, window_explicit);
        chunk_size_bytes = plan.chunk_size_bytes;
        const double budget_mib = static_cast<double>(plan.budget_bytes) / (1024.0 * 1024.0);
        const double est_mib = static_cast<double>(plan.estimated_input_bytes) / (1024.0 * 1024.0);
        const double chunk_mib = static_cast<double>(plan.chunk_size_bytes) / (1024.0 * 1024.0);
        fprintf(stderr,
                "[kd-racon::budget] budget=%.1f MiB, est_input=%.1f MiB, chunk=%.1f MiB, threads=%u->%u, window=%u->%u\n",
                budget_mib, est_mib, chunk_mib, num_threads, plan.recommended_threads,
                window_length, plan.recommended_window);
        if (plan.input_exceeds_budget) {
            fprintf(stderr,
                    "[kd-racon::budget] warning: estimated resident input (%.1f MiB) exceeds budget (%.1f MiB); "
                    "consider partitioning target contigs into smaller chunks.\n",
                    est_mib, budget_mib);
        }
        if (plan.window_capped) {
            fprintf(stderr,
                    "[kd-racon::budget] warning: capped window length from %u to %u to fit tight budget; "
                    "pass -w explicitly to override.\n",
                    window_length, plan.recommended_window);
        }
        num_threads = plan.recommended_threads;
        window_length = plan.recommended_window;
    }

    auto polisher = racon::createPolisher(input_paths[0], input_paths[1],
        input_paths[2], type == 0 ? racon::PolisherType::kC :
        racon::PolisherType::kF, window_length, quality_threshold,
        error_threshold, trim, match, mismatch, gap, num_threads,
        cudapoa_batches, cuda_banded_alignment, cudaaligner_batches,
        cudaaligner_band_width);
    polisher->set_chunk_size(chunk_size_bytes);

    polisher->initialize();

    std::vector<std::unique_ptr<racon::Sequence>> polished_sequences;
    polisher->polish(polished_sequences, drop_unpolished_sequences);

    for (const auto& it: polished_sequences) {
        fprintf(stdout, ">%s\n%s\n", it->name().c_str(), it->data().c_str());
    }

    return 0;
}

void help() {
    printf(
        "usage: kd-racon [options ...] <sequences> <overlaps> <target sequences>\n"
        "\n"
        "    #default output is stdout\n"
        "    <sequences>\n"
        "        input file in FASTA/FASTQ format (can be compressed with gzip)\n"
        "        containing sequences used for correction\n"
        "    <overlaps>\n"
        "        input file in MHAP/PAF/SAM format (can be compressed with gzip)\n"
        "        containing overlaps between sequences and target sequences\n"
        "    <target sequences>\n"
        "        input file in FASTA/FASTQ format (can be compressed with gzip)\n"
        "        containing sequences which will be corrected\n"
        "\n"
        "    options:\n"
        "        -u, --include-unpolished\n"
        "            output unpolished target sequences\n"
        "        -f, --fragment-correction\n"
        "            perform fragment correction instead of contig polishing\n"
        "            (overlaps file should contain dual/self overlaps!)\n"
        "        -w, --window-length <int>\n"
        "            default: 500\n"
        "            size of window on which POA is performed\n"
        "        -q, --quality-threshold <float>\n"
        "            default: 10.0\n"
        "            threshold for average base quality of windows used in POA\n"
        "        -e, --error-threshold <float>\n"
        "            default: 0.3\n"
        "            maximum allowed error rate used for filtering overlaps\n"
        "        --no-trimming\n"
        "            disables consensus trimming at window ends\n"
        "        -m, --match <int>\n"
        "            default: 3\n"
        "            score for matching bases\n"
        "        -x, --mismatch <int>\n"
        "            default: -5\n"
        "            score for mismatching bases\n"
        "        -g, --gap <int>\n"
        "            default: -4\n"
        "            gap penalty (must be negative)\n"
        "        -t, --threads <int>\n"
        "            default: 1\n"
        "            number of threads\n"
        "        --memory-budget <SIZE>\n"
        "            advisory RAM budget (e.g. 256M, 2G, 4GiB, or auto)\n"
        "            scales parser chunking and caps worker concurrency\n"
        "        --doctor [--json]\n"
        "            print host architecture, RAM, SPOA SIMD backend, and libdeflate status\n"
        "        --version\n"
        "            prints the version number\n"
        "        -h, --help\n"
        "            prints the usage\n"
#ifdef CUDA_ENABLED
        "        -c, --cudapoa-batches <int>\n"
        "            default: 0\n"
        "            number of batches for CUDA accelerated polishing per GPU\n"
        "        -b, --cuda-banded-alignment\n"
        "            use banding approximation for alignment on GPU\n"
        "        --cudaaligner-batches <int>\n"
        "            default: 0\n"
        "            number of batches for CUDA accelerated alignment per GPU\n"
        "        --cudaaligner-band-width <int>\n"
        "            default: 0\n"
        "            Band width for cuda alignment. Must be >= 0. Non-zero allows user defined \n"
        "            band width, whereas 0 implies auto band width determination.\n"
#endif
    );
}
