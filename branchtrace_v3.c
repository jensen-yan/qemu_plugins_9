/*
 * Branch Trace Plugin for ChampSim Branch Predictor (Version 3)
 * Uses Capstone + Instruction-level analysis for accurate branch detection
 */
#include <inttypes.h>
#include <stdio.h>
#include <glib.h>
#include <capstone/capstone.h>
#include <capstone/riscv.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

typedef enum {
    BRANCH_COND = 0,     // conditional branch (beq, bne, blt, etc.)
    BRANCH_UNCOND = 1    // unconditional jump (jal, jalr, j, call, ret)
} BranchType;

typedef struct {
    uint64_t pc;
    BranchType type;
    bool taken;
} BranchRecord;

// 指令信息结构，在翻译时存储，执行时使用
typedef struct {
    uint64_t pc;
    bool is_branch;
    BranchType branch_type;
    uint64_t fall_through;  // 下一条指令地址
} InstructionInfo;

#define BUFFER_SIZE 4096
static BranchRecord branch_buffer[BUFFER_SIZE];
static int buffer_index = 0;
static FILE *trace_file = NULL;
static uint64_t total_branches = 0;
static uint64_t total_instructions = 0;

// Plugin options
static bool binary_output = false;  // 是否输出二进制文件
static bool compress_pc = false;    // 是否压缩PC
static bool debug_mode = false;     // 是否开启调试模式
static char *output_filename = NULL;

// PC压缩状态
static uint64_t last_pc = 0;

// 状态跟踪分支taken检测（指令级别）
static uint64_t last_branch_pc = 0;
static uint64_t last_fall_through = 0;
static BranchType last_branch_type = BRANCH_COND;
static bool pending_branch = false;

// Capstone disassembler handle
static csh capstone_handle = 0;

static void flush_buffer(void)
{
    if (buffer_index == 0 || !trace_file) {
        return;
    }
    
    if (binary_output) {
        for (int i = 0; i < buffer_index; i++) {
            BranchRecord *rec = &branch_buffer[i];
            if (compress_pc) {
                int32_t pc_delta = (int32_t)(rec->pc - last_pc);
                fwrite(&pc_delta, sizeof(int32_t), 1, trace_file);
                last_pc = rec->pc;
            } else {
                fwrite(&rec->pc, sizeof(uint64_t), 1, trace_file);
            }
            
            uint8_t info = (rec->type << 1) | (rec->taken ? 1 : 0);
            fwrite(&info, sizeof(uint8_t), 1, trace_file);
        }
    } else {
        for (int i = 0; i < buffer_index; i++) {
            BranchRecord *rec = &branch_buffer[i];
            const char *type_str;
            switch (rec->type) {
                case BRANCH_COND: type_str = "COND"; break;
                case BRANCH_UNCOND: type_str = "UNCOND"; break;
                default: type_str = "UNKNOWN"; break;
            }
            fprintf(trace_file, "0x%016lx %s %s\n", 
                   rec->pc, type_str, rec->taken ? "T" : "N");
        }
    }
    
    fflush(trace_file);
    buffer_index = 0;
}

static void record_branch(uint64_t pc, BranchType type, bool taken)
{
    if (buffer_index >= BUFFER_SIZE) {
        flush_buffer();
    }
    
    branch_buffer[buffer_index].pc = pc;
    branch_buffer[buffer_index].type = type;
    branch_buffer[buffer_index].taken = taken;
    buffer_index++;
    total_branches++;
    
    if (debug_mode) {
        const char *type_str;
        switch (type) {
            case BRANCH_COND: type_str = "COND"; break;
            case BRANCH_UNCOND: type_str = "UNCOND"; break;
            default: type_str = "UNKNOWN"; break;
        }
        printf("[DEBUG] Branch: 0x%lx %s %s\n", pc, type_str, taken ? "T" : "N");
    }
}

// 使用Capstone分析指令是否为分支以及分支类型
static bool analyze_instruction_with_capstone(uint64_t pc, const void *insn_bytes, 
                                             size_t insn_size, bool *is_branch, 
                                             BranchType *branch_type)
{
    if (!capstone_handle || !insn_bytes || insn_size == 0 || insn_size > 8) {
        return false;
    }
    
    // 额外的安全检查：确保指针看起来合理
    if ((uintptr_t)insn_bytes < 0x1000) {  // 避免NULL或非常小的地址
        return false;
    }
    
    cs_insn *insn;
    size_t count = cs_disasm(capstone_handle, (const uint8_t*)insn_bytes, 
                            insn_size, pc, 1, &insn);
    
    if (count == 0) {
        if (debug_mode) {
            printf("[DEBUG] Capstone failed to disassemble at 0x%lx, size=%zu\n", pc, insn_size);
        }
        return false;
    }
    
    *is_branch = false;
    *branch_type = BRANCH_COND;
    
    // 检查指令组，判断是否为分支指令
    for (int i = 0; i < insn->detail->groups_count; i++) {
        uint8_t group = insn->detail->groups[i];
        
        if (group == CS_GRP_JUMP || group == CS_GRP_CALL || 
            group == CS_GRP_RET || group == CS_GRP_BRANCH_RELATIVE) {
            *is_branch = true;
            
            // 简单分类：只区分条件分支和无条件分支
            switch (insn->id) {
                // 标准条件分支指令
                case RISCV_INS_BEQ:
                case RISCV_INS_BNE:
                case RISCV_INS_BLT:
                case RISCV_INS_BGE:
                case RISCV_INS_BLTU:
                case RISCV_INS_BGEU:
                // 压缩条件分支指令
                case RISCV_INS_C_BEQZ:
                case RISCV_INS_C_BNEZ:
                    *branch_type = BRANCH_COND;
                    break;
                
                // 所有其他分支指令都是无条件的
                // 包括：jal, jalr, j, call, ret, c.j, c.jal, c.jr, c.jalr等
                default:
                    *branch_type = BRANCH_UNCOND;
                    break;
            }
            break;
        }
    }
    
    if (debug_mode && *is_branch) {
        printf("[DEBUG] Capstone analysis: %s at 0x%lx is branch type %d\n",
               insn->mnemonic, pc, *branch_type);
    }
    
    cs_free(insn, count);
    return true;
}

// 指令执行回调：处理分支检测和taken判断
static void vcpu_insn_exec(unsigned int cpu_index, void *udata)
{
    InstructionInfo *insn_info = (InstructionInfo *)udata;
    total_instructions++;
    
    if (debug_mode) {
        printf("[DEBUG] Insn exec: 0x%lx, is_branch=%d\n", 
               insn_info->pc, insn_info->is_branch);
    }
    
    // Step 1: 处理上一条分支指令的taken判断
    if (pending_branch) {
        bool taken;
        
        if (last_branch_type == BRANCH_COND) {
            // 对于条件分支：比较当前执行的指令地址
            // - 如果当前指令是fall-through地址 -> not taken
            // - 如果当前指令不是fall-through地址 -> taken
            taken = (insn_info->pc != last_fall_through);
            
            if (debug_mode) {
                printf("[DEBUG] Resolving conditional branch:\n");
                printf("  Branch PC: 0x%lx\n", last_branch_pc);
                printf("  Expected fall-through: 0x%lx\n", last_fall_through);
                printf("  Actual next PC: 0x%lx\n", insn_info->pc);
                printf("  Result: %s\n", taken ? "TAKEN" : "NOT_TAKEN");
            }
        } else {
            // 无条件分支总是taken
            taken = true;
            
            if (debug_mode) {
                printf("[DEBUG] Resolving unconditional branch: TAKEN\n");
            }
        }
        
        // 记录分支结果
        record_branch(last_branch_pc, last_branch_type, taken);
        pending_branch = false;
    }
    
    // Step 2: 如果当前指令是分支，设置为pending状态
    if (insn_info->is_branch) {
        last_branch_pc = insn_info->pc;
        last_branch_type = insn_info->branch_type;
        last_fall_through = insn_info->fall_through;
        pending_branch = true;
        
        if (debug_mode) {
            printf("[DEBUG] Setting branch as pending:\n");
            printf("  Branch PC: 0x%lx\n", last_branch_pc);
            printf("  Fall-through: 0x%lx\n", last_fall_through);
        }
    }
}

// TB翻译回调：为每条指令准备信息并注册执行回调
static void vcpu_tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    size_t n_insns = qemu_plugin_tb_n_insns(tb);
    uint64_t tb_start = qemu_plugin_tb_vaddr(tb);
    
    if (debug_mode) {
        printf("[DEBUG] TB TRANS: 0x%lx with %zu insns\n", tb_start, n_insns);
    }
    
    // 为TB中的每条指令设置执行回调
    for (size_t i = 0; i < n_insns; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        
        // 创建指令信息
        InstructionInfo *insn_info = g_new0(InstructionInfo, 1);
        insn_info->pc = pc;
        insn_info->is_branch = false;
        insn_info->fall_through = pc + qemu_plugin_insn_size(insn);
        
        // 使用Capstone分析指令
        bool is_branch = false;
        BranchType branch_type = BRANCH_COND;
        
        // 获取指令字节和大小 - 添加安全检查
        size_t insn_size = qemu_plugin_insn_size(insn);
        const void *insn_bytes = NULL;
        
        if (debug_mode) {
            char *disas = qemu_plugin_insn_disas(insn);
            printf("[DEBUG] Instruction at 0x%lx: %s (size=%zu)\n", 
                   pc, disas ? disas : "NULL_DISASM", insn_size);
            if (disas) g_free(disas);
        }
        
        // 安全地获取指令数据
        if (insn_size > 0 && insn_size <= 8) {  // RISC-V指令最大8字节
            insn_bytes = qemu_plugin_insn_data(insn);
        }
        
        // 使用Capstone分析是否为分支指令
        if (insn_bytes && analyze_instruction_with_capstone(pc, insn_bytes, insn_size, 
                                            &is_branch, &branch_type)) {
            insn_info->is_branch = is_branch;
            insn_info->branch_type = branch_type;
            
            if (debug_mode && is_branch) {
                printf("[DEBUG] Found branch instruction: 0x%lx, type=%d\n",
                       pc, branch_type);
            }
        } else {
            // Capstone分析失败，fallback到字符串匹配
            char *disas = qemu_plugin_insn_disas(insn);
            if (disas) {
                // 简化的字符串匹配作为fallback
                if (strstr(disas, "b") || strstr(disas, "j") || strstr(disas, "ret")) {
                    insn_info->is_branch = true;
                    insn_info->branch_type = BRANCH_COND; // 默认为条件分支
                    
                    if (debug_mode) {
                        printf("[DEBUG] Fallback: Found branch instruction: 0x%lx, disas=%s\n",
                               pc, disas);
                    }
                }
                g_free(disas);
            }
        }
        
        // 注册指令执行回调
        qemu_plugin_register_vcpu_insn_exec_cb(
            insn, vcpu_insn_exec, QEMU_PLUGIN_CB_NO_REGS, insn_info);
    }
}

static void plugin_exit(qemu_plugin_id_t id, void *p)
{
    // 处理程序结束时可能还有的pending分支
    if (pending_branch) {
        bool taken = true; // 程序结束时的分支通常是taken
        record_branch(last_branch_pc, last_branch_type, taken);
        
        if (debug_mode) {
            printf("[DEBUG] Program exit: resolving final pending branch as TAKEN\n");
        }
    }
    
    flush_buffer();
    
    if (trace_file) {
        fclose(trace_file);
    }
    
    // 清理Capstone
    if (capstone_handle) {
        cs_close(&capstone_handle);
    }
    
    // g_autoptr(GString) report = g_string_new("");
    printf("Branch Trace Summary (v3 - Instruction-level analysis):\n"
                          "Total instructions: %" PRIu64 "\n"
                          "Total branches: %" PRIu64 "\n"
                          "Branch ratio: %.2f%%\n",
                          total_instructions, total_branches,
                          total_instructions > 0 ? 
                          (double)total_branches * 100.0 / total_instructions : 0.0);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    // 初始化Capstone反汇编器
    if (cs_open(CS_ARCH_RISCV, CS_MODE_RISCV64, &capstone_handle) != CS_ERR_OK) {
        fprintf(stderr, "Failed to initialize Capstone disassembler\n");
        return -1;
    }
    
    // 启用详细信息（用于获取指令组信息）
    cs_option(capstone_handle, CS_OPT_DETAIL, CS_OPT_ON);
    
    output_filename = g_strdup("branch_trace_v3.txt");
    
    for (int i = 0; i < argc; i++) {
        char *opt = argv[i];
        g_auto(GStrv) tokens = g_strsplit(opt, "=", 2);
        
        if (g_strcmp0(tokens[0], "output") == 0) {
            g_free(output_filename);
            output_filename = g_strdup(tokens[1]);
        } else if (g_strcmp0(tokens[0], "binary") == 0) {
            if (!qemu_plugin_bool_parse(tokens[0], tokens[1], &binary_output)) {
                fprintf(stderr, "boolean argument parsing failed: %s\n", opt);
                return -1;
            }
        } else if (g_strcmp0(tokens[0], "compress") == 0) {
            if (!qemu_plugin_bool_parse(tokens[0], tokens[1], &compress_pc)) {
                fprintf(stderr, "boolean argument parsing failed: %s\n", opt);
                return -1;
            }
        } else if (g_strcmp0(tokens[0], "debug") == 0) {
            if (!qemu_plugin_bool_parse(tokens[0], tokens[1], &debug_mode)) {
                fprintf(stderr, "boolean argument parsing failed: %s\n", opt);
                return -1;
            }
        } else {
            fprintf(stderr, "option parsing failed: %s\n", opt);
            return -1;
        }
    }
    
    if (binary_output) {
        trace_file = fopen(output_filename, "wb");
    } else {
        trace_file = fopen(output_filename, "w");
    }
    
    if (!trace_file) {
        fprintf(stderr, "Failed to open output file: %s\n", output_filename);
        return -1;
    }
    
    if (!binary_output) {
        fprintf(trace_file, "# Branch Trace for ChampSim (v3 - Instruction analysis)\n");
        fprintf(trace_file, "# Format: PC TYPE TAKEN\n");
        fprintf(trace_file, "# TYPE: COND/UNCOND\n");
        fprintf(trace_file, "# TAKEN: T/N\n");
    }
    
    qemu_plugin_register_vcpu_tb_trans_cb(id, vcpu_tb_trans);
    qemu_plugin_register_atexit_cb(id, plugin_exit, NULL);
    
    return 0;
}