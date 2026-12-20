/* SPDX-License-Identifier: MIT */
#include "main/mtypes.h"
#include "compiler/glsl/standalone.h"
#include "compiler/nir/nir.h"
#include "program/program.h"
#include "nvc0_stages.h"
#include <stdio.h>
#include <stdlib.h>

#include "compiler/glsl/gl_nir_linker.h"
#include "compiler/glsl/linker_util.h"
#include "compiler/glsl/string_to_uint_map.h"
#include <ctype.h>
#include <string.h>

struct gl_shader_program *compileGm206Shaders(struct gl_context *ctx, unsigned version,
    unsigned count, char **paths, const nir_shader_compiler_options *stage_options);

struct Stage {
    uint8_t* image;
    uint32_t size, regs, uniforms;
};
struct Symbol {
    char* name;
    uint32_t kind, type, count, location, hardware[2];
};
struct Bundle {
    struct Stage stages[2];
    struct Symbol* symbols;
    unsigned count, capacity;
};

static bool report_error(const char* reason)
{
    fprintf(stdout, "gm206glslc: %s\n", reason);
    return false;
}
static bool put_word(FILE* file, uint32_t word)
{
    uint8_t data[] = {word >> 24, word >> 16, word >> 8, word};
    return fwrite(data, sizeof(data), 1, file) == 1;
}

static bool symbol(struct Bundle* b, const char* name, unsigned kind, unsigned type, unsigned count,
    unsigned location, unsigned stage, unsigned hardware)
{
    unsigned i;
    for (i = 0; i < b->count; ++i) {
        struct Symbol* sym = &b->symbols[i];
        if (sym->kind == kind && !strcmp(sym->name, name)) {
            if (sym->hardware[stage] != UINT32_MAX || sym->count != count || sym->type != type ||
                sym->location != location) return report_error("conflicting linked symbol");
            break;
        }
    }
    if (i == b->count) {
        if (b->count == b->capacity) {
            unsigned cap = b->capacity ? 2*b->capacity : 16;
            if (cap > 65536) return report_error("reflection size exceeds limit");
            struct Symbol* table = realloc(b->symbols, cap*sizeof(*table));
            if (!table) return false;
            b->symbols = table;
            b->capacity = cap;
        }
        char* key = strdup(name);
        if (!key) return false;
        b->symbols[i] = (struct Symbol){key,kind,type,count,location,{UINT32_MAX,UINT32_MAX}};
        ++b->count;
    }
    b->symbols[i].hardware[stage] = hardware;
    return true;
}
static bool write_bundle(FILE* f, const struct Bundle* b)
{
    uint32_t strsize=0;
    for(unsigned i=0;i<b->count;++i) strsize+=strlen(b->symbols[i].name)+1;
    unsigned syms=88, strings=syms+28*b->count, vp=(strings+strsize+3u)&~3u;
    unsigned fp=vp+b->stages[0].size, total=fp+b->stages[1].size;
    const uint32_t header[]={0x4e564750,1,total,0x126,2,40,b->count,syms,strings,strsize};
    for(unsigned i=0;i<10;++i) if(!put_word(f,header[i]))return false;
    for(unsigned i=0;i<2;++i){
        const struct Stage* s=&b->stages[i];
        const uint32_t words[]={i?5:1,i?fp:vp,s->size,s->regs,s->uniforms,0};
        for(unsigned j=0;j<6;++j) if(!put_word(f,words[j]))return false;
    }
    unsigned offset=0;
    for(unsigned i=0;i<b->count;++i){
        const struct Symbol* s=&b->symbols[i];
        const uint32_t words[]={s->kind,offset,s->type,s->count,s->location,s->hardware[0],s->hardware[1]};
        for(unsigned j=0;j<7;++j)if(!put_word(f,words[j]))return false;
        offset+=strlen(s->name)+1;
    }
    for(unsigned i=0;i<b->count;++i){
        size_t bytes=strlen(b->symbols[i].name)+1;
        if(fwrite(b->symbols[i].name,bytes,1,f)!=1)return false;
    }
    for(unsigned i=strings+strsize;i<vp;++i)if(putc(0,f)==EOF)return false;
    for(unsigned i=0;i<2;++i)if(fwrite(b->stages[i].image,b->stages[i].size,1,f)!=1)return false;
    return true;
}
static unsigned uniform_slots(const struct glsl_type *t, bool bindless)
{
    return glsl_count_vec4_slots(t, false, bindless);
}

static bool emit(nir_shader *nir, const struct gl_shader_program* program_data,
    struct Bundle* bundle, unsigned stage)
{
    struct nv50_ir_prog_info in = {0};
    struct nv50_ir_prog_info_out out = {0};
    struct nvc0_program program = {0};

    in.target = 0x126;
    in.type = nir->info.stage;
    in.optLevel = 4;
    /* Each stage's CB1 holds its own array of 32-bit TIC/TSC handles. */
    in.io.auxCBSlot = 1;
    in.io.msInfoCBSlot = 15;
    in.assignSlots = nvc0_program_assign_varying_slots;
    in.bin.nir = nir;
    nir->options = nv50_ir_nir_shader_compiler_options(in.target, in.type);
    struct Stage* linked = &bundle->stages[stage];
    if (nir->info.num_ssbos || nir->info.num_images || nir->info.num_ubos)
        return report_error("image or explicit buffer resources require an additional driver binding");
    unsigned slots = 0;
    nir_foreach_variable_with_modes(v, nir, nir_var_uniform) {
        v->data.driver_location = slots;
        if (v->data.location < 0 || (unsigned)v->data.location >= program_data->data->NumUniformStorage)
            return report_error("unmapped default uniform");
        const struct gl_uniform_storage* u = &program_data->data->UniformStorage[v->data.location];
        bool sampler = u->type && (u->type->gl_type == GL_SAMPLER_2D || u->type->gl_type == GL_SAMPLER_CUBE);
        if (u->builtin || u->hidden || u->block_index != -1 || !u->type ||
            (!sampler && !glsl_type_is_numeric(u->type) && !glsl_type_is_boolean(u->type)))
            return report_error("unhandled uniform type");
        unsigned count = u->array_elements ? u->array_elements : 1;
        unsigned hardware = slots * 16;
        if (sampler) {
            hardware = u->opaque[nir->info.stage].index;
            if (!u->opaque[nir->info.stage].active || count > 16 || hardware > 16 - count)
                return report_error("invalid stage sampler binding");
            v->data.binding = hardware;
        }
        const char* name = u->name.string;
        char* canonical = NULL;
        size_t length = strlen(name);
        if (u->array_elements && (length < 3 || strcmp(name+length-3,"[0]"))) {
            canonical = malloc(length+4);
            if (!canonical) return false;
            memcpy(canonical,name,length);
            memcpy(canonical+length,"[0]",4);
            name = canonical;
        }
        bool recorded = symbol(bundle,name,sampler ? 3 : 2,u->type->gl_type,count,
            u->remap_location,stage,hardware);
        free(canonical);
        if (!recorded) return false;
        if (!sampler)
            slots += uniform_slots(v->type, false);
    }
    if (slots > 4096) return report_error("default uniforms exceed 64 KiB");
    linked->uniforms = 16*slots;
    nir->num_uniforms = slots;
    NIR_PASS(_, nir, nir_lower_samplers);
    NIR_PASS(_, nir, nir_lower_io, nir_var_uniform, uniform_slots, (nir_lower_io_options)0);
    if (nir->options->lower_uniforms_to_ubo) {
        NIR_PASS(_, nir, nir_lower_uniforms_to_ubo, false, false);
    }
    nir_assign_io_var_locations(nir, nir_var_shader_in);
    nir_assign_io_var_locations(nir, nir_var_shader_out);
    if (!stage) {
        nir_foreach_variable_with_modes(v, nir, nir_var_shader_in) {
            if (v->data.location < VERT_ATTRIB_GENERIC0) continue;
            const struct glsl_type* t=glsl_without_array(v->type);
            unsigned count=glsl_type_is_array(v->type)?glsl_array_size(v->type):1;
            if(!symbol(bundle,v->name,1,t->gl_type,count,v->data.location-VERT_ATTRIB_GENERIC0,
                0,v->data.driver_location)) return false;
        }
    }
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

    bool ok = false;
    int codegen = nv50_ir_generate_code(&in, &out);
    if (codegen || !out.bin.code || !out.bin.codeSize) {
        fprintf(stdout, "gm206glslc: %s stage code generation failed (%d)\n",
            stage ? "fragment" : "vertex", codegen);
        goto done;
    }
    if (out.bin.tlsSpace || out.io.globalAccess || out.bin.relocData) {
        fprintf(stdout, "%s stage requires %u local bytes per thread, global access 0x%x, relocation %s\n",
            stage ? "fragment" : "vertex", out.bin.tlsSpace, out.io.globalAccess,
            out.bin.relocData ? "yes" : "no");
        goto done;
    }
    if (out.bin.fixupData)
        nv50_ir_apply_fixups(out.bin.fixupData, out.bin.code, false, false, 0, false);
    int status = in.type == MESA_SHADER_VERTEX ?
        nvc0_vp_gen_header(&program, &out) : nvc0_fp_gen_header(&program, &out);
    if (status)
        goto done;

    linked->regs = MAX2(4, out.bin.maxGPR+1);
    linked->size = 80+out.bin.codeSize;
    linked->image = malloc(linked->size);
    if (!linked->image)
        goto done;
    for(unsigned i=0;i<linked->size/4;++i){
        uint32_t w=i<20?program.hdr[i]:out.bin.code[i-20];
        linked->image[4*i]=w; linked->image[4*i+1]=w>>8;
        linked->image[4*i+2]=w>>16; linked->image[4*i+3]=w>>24;
    }
    ok = true;

done:
    free(out.bin.code);
    free(out.bin.fixupData);
    free(out.bin.relocData);
    return ok;
}

static bool apply_bindings(struct gl_shader_program* prog,const char* path)
{
    FILE* f=fopen(path,"r");
    if (!f) return report_error("could not open attribute bindings");
    bool ok=true;
    char line[2048],name[1024],tail[2];
    while(fgets(line,sizeof(line),f)){
        unsigned loc;
        int n=sscanf(line,"%u %1023s %1s",&loc,name,tail);
        if(n==EOF) continue;
        if(n!=2 || loc>=16 || !strncmp(name,"gl_",3)){ok=false;break;}
        string_to_uint_map_put(prog->AttributeBindings,loc+VERT_ATTRIB_GENERIC0,name);
    }
    if(ferror(f))ok=false;
    fclose(f);
    return ok || report_error("invalid attribute binding");
}
int gm206CompileJob(int argc, char **argv)
{
    bool check = argc == 3 && !strncmp(argv[1], "CHECK", 5);
    bool link = argc == 6 && !strncmp(argv[1], "ES", 2);
    if (!check && !link)
        return 20;

    const char *profile = argv[1] + (check ? 5 : 2);
    unsigned version = 0;
    if (!strcmp(profile, "100")) version = 100;
    if (!strcmp(profile, "300")) version = 300;
    if (!strcmp(profile, "310")) version = 310;
    if (!version)
        return 20;

    unsigned align = __alignof__(struct gl_context);
    void *storage = calloc(1, sizeof(struct gl_context) + align - 1);
    if (!storage)
        return 20;

    unsigned stages_to_compile = check ? 1 : 2;
    struct gl_context *ctx = (void *)(((uintptr_t)storage + align - 1) & ~(uintptr_t)(align - 1));
    /* The linker needs the target's loop-unrolling limits while local arrays
     * still have GLSL types. Keep stage IO in variables until reflection. */
    const unsigned stages[] = {MESA_SHADER_VERTEX, MESA_SHADER_FRAGMENT};
    nir_shader_compiler_options stage_options[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        const nir_shader_compiler_options *target = nv50_ir_nir_shader_compiler_options(0x126, stages[i]);
        stage_options[i].discard_is_demote = target->discard_is_demote;
        /* NIR builds derivatives before the backend receives the linked shader. */
        stage_options[i].scalarize_ddx = target->scalarize_ddx;
        stage_options[i].max_unroll_iterations = target->max_unroll_iterations;
    }
    struct gl_shader_program *program = compileGm206Shaders(ctx, version, stages_to_compile, argv + 2,
        stage_options);
    int result = 10;
    struct Bundle data = {0};
    if (!program || program->NumShaders != stages_to_compile)
        goto done;
    for (unsigned i = 0; i < stages_to_compile; ++i) {
        if (!program->Shaders[i]->CompileStatus)
            goto done;
    }
    if (check) {
        result = 0;
        goto done;
    }
    if (!apply_bindings(program, argv[4]))
        goto done;
    link_shaders_init(ctx, program);
    if (!gl_nir_link_glsl(ctx, program) || !program->data->LinkStatus) {
        fprintf(stdout, "%s\n", program->data->InfoLog ? program->data->InfoLog : "link failed");
        goto done;
    }

    for (unsigned i = 0; i < 2; ++i) {
        struct gl_linked_shader* st = program->_LinkedShaders[stages[i]];
        if (!st || !st->Program || !st->Program->nir || !emit(st->Program->nir, program, &data, i))
            goto done;
    }

    result = 20;
    FILE* f = fopen(argv[5], "wb");
    if (f) {
        bool ok = write_bundle(f, &data);
        if (fclose(f) == 0 && ok)
            result = 0;
        else
            remove(argv[5]);
    }

done:
    for (unsigned i = 0; i < data.count; ++i)
        free(data.symbols[i].name);
    free(data.symbols);
    free(data.stages[0].image);
    free(data.stages[1].image);
    if (program)
        standalone_compiler_cleanup(program, ctx);
    free(storage);
    return result;
}
