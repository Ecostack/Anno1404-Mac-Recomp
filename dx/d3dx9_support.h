// Guest-owned ID3DXBuffer storage shared by D3DX image/effect entry points.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
struct X86;
uint32_t d3dx9_buffer(const void *data, uint32_t size);
void d3dx9_resources_register();
uint32_t d3dx9_compile_effect(X86 *cpu, uint32_t source, uint32_t bytes, uint32_t defines,
                              uint32_t include, uint32_t flags, std::vector<uint8_t> &bytecode,
                              std::string &diagnostic);

bool d3dx9_hlsl_available();
