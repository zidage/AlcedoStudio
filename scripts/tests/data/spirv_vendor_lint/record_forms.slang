//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Test kernels of scripts/vulkan/spirv_vendor_lint.py. Each .spv of this folder is one kernel of
// this file, compiled with the flags of alcedo_add_slang_kernels (slangc 2025.17.2):
//
//   slangc record_forms.slang -target spirv -profile spirv_1_6 -fvk-use-scalar-layout
//          -fvk-use-entrypoint-name -O2 -entry <kernel> -o <kernel>.spv
//
// two_entry_points.spv has two kernels in one module:
//
//   slangc record_forms.slang ... -entry record_element_address -entry record_constant_index
//          -o two_entry_points.spv

struct Pattern {
  int width;
  int height;
};

struct Record {
  int   width;
  int   colors[4];
  float scale;
};

// A record with a struct member, against the record rule of raw_utils.slangh.
struct NestedRecord {
  int     tile;
  Pattern pattern;
};

// A row of an array of structs at a buffer address (SharpenRow of sharpen.slang).
struct Row {
  float fine;
  float coarse;
  uint  extrema;
};

struct PushConstants {
  uint64_t record;
  uint64_t output;
};

// V1: `record->array[i]`.
[shader("compute")]
[numthreads(64, 1, 1)]
void record_array_index(uint3 id: SV_DispatchThreadID, uniform PushConstants push) {
  Record* record = (Record*)(push.record);
  int*    output = (int*)(push.output);
  output[id.x]   = record->colors[int(id.x) & 3];
}

// The safe form of V1: the element address by integer arithmetic.
[shader("compute")]
[numthreads(64, 1, 1)]
void record_element_address(uint3 id: SV_DispatchThreadID, uniform PushConstants push) {
  Record* record = (Record*)(push.record);
  int*    output = (int*)(push.output);
  output[id.x]   = *((int*)(push.record + 4 + uint64_t(id.x & 3) * 4)) + record->width;
}

// A constant index into an array member: no rule.
[shader("compute")]
[numthreads(64, 1, 1)]
void record_constant_index(uint3 id: SV_DispatchThreadID, uniform PushConstants push) {
  Record* record = (Record*)(push.record);
  float*  output = (float*)(push.output);
  output[id.x]   = float(record->colors[1]) * record->scale;
}

// V3: `params->pattern.width`.
[shader("compute")]
[numthreads(64, 1, 1)]
void nested_record_member(uint3 id: SV_DispatchThreadID, uniform PushConstants push) {
  NestedRecord* record = (NestedRecord*)(push.record);
  int*          output = (int*)(push.output);
  output[id.x]         = record->pattern.width * record->tile;
}

// V4: `((Row*)address)[i]`.
[shader("compute")]
[numthreads(64, 1, 1)]
void row_array_element(uint3 id: SV_DispatchThreadID, uniform PushConstants push) {
  Row* rows = (Row*)(push.record);
  Row  row;
  row.fine          = float(id.x);
  row.coarse        = rows[id.x].fine;
  row.extrema       = id.x;
  ((Row*)(push.output))[id.x] = row;
}

// The safe form of V4: the word address by integer arithmetic.
[shader("compute")]
[numthreads(64, 1, 1)]
void row_words(uint3 id: SV_DispatchThreadID, uniform PushConstants push) {
  uint* input  = (uint*)(push.record + 12u * uint64_t(id.x));
  uint* output = (uint*)(push.output + 12u * uint64_t(id.x));
  output[0]    = asuint(float(id.x));
  output[1]    = input[0];
  output[2]    = id.x;
}
