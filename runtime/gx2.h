// The graphics commands: name, then how many words, or struct size and words.
#pragma once
enum { SURFACE = 29, TEXTURE = 39, COLOR_BUFFER = 39, DEPTH_BUFFER = 43, ATTRIB = 32 };   // words; ATTRIB in bytes

#define COMMANDS(WORDS, REALS, THING, UNIFORMS, BORDER) \
    WORDS(DrawEx, 4) WORDS(DrawIndexedEx, 6) WORDS(CallDisplayList, 2) WORDS(DirectCallDisplayList, 2) \
    WORDS(SetAttribBuffer, 4) WORDS(SetBlendControl, 8) WORDS(SetColorControl, 4) WORDS(SetCullOnlyControl, 3) \
    WORDS(SetDepthOnlyControl, 3) WORDS(SetDepthStencilControl, 13) WORDS(SetStencilMask, 6) WORDS(SetPolygonControl, 9) \
    WORDS(SetAlphaToMask, 2) WORDS(SetTargetChannelMasks, 8) WORDS(SetScissor, 4) WORDS(SetPrimitiveRestartIndex, 1) \
    WORDS(SetRasterizerClipControl, 2) WORDS(SetShaderModeEx, 7) WORDS(SetStreamOutEnable, 1) WORDS(SetTessellation, 3) \
    WORDS(SetFetchShader, 1) WORDS(SetVertexShader, 1) WORDS(SetPixelShader, 1) WORDS(SetGeometryShader, 1) \
    WORDS(SetVertexUniformBlock, 3) WORDS(SetPixelUniformBlock, 3) WORDS(SetGeometryUniformBlock, 3) \
    WORDS(SetGeometryShaderInputRingBuffer, 2) WORDS(SetGeometryShaderOutputRingBuffer, 2) \
    WORDS(Invalidate, 3) WORDS(Flush, 0) WORDS(SetContextState, 1) WORDS(SetDefaultState, 0) \
    WORDS(QueryBegin, 2) WORDS(QueryEnd, 2) WORDS(QueryBeginConditionalRender, 4) WORDS(QueryEndConditionalRender, 0) \
    WORDS(SetStreamOutBuffer, 2) WORDS(SetStreamOutContext, 3) WORDS(SaveStreamOutContext, 2) \
    REALS(SetBlendConstantColor, 4) REALS(SetPolygonOffset, 5) REALS(SetViewport, 6) REALS(SetLineWidth, 1) REALS(SetPointSize, 2) \
    REALS(SetPointLimits, 2) REALS(SetMaxTessellationLevel, 1) REALS(SetMinTessellationLevel, 1) \
    THING(SetBlendControlReg, 2, 0) THING(SetBlendConstantColorReg, 4, 0) THING(SetColorControlReg, 1, 0) \
    THING(SetDepthStencilControlReg, 1, 0) THING(SetPolygonControlReg, 1, 0) THING(SetPolygonOffsetReg, 5, 0) \
    THING(SetStencilMaskReg, 2, 0) THING(SetTargetChannelMasksReg, 1, 0) THING(SetAlphaTestReg, 2, 0) \
    THING(SetVertexTexture, TEXTURE, 1) THING(SetPixelTexture, TEXTURE, 1) THING(SetGeometryTexture, TEXTURE, 1) \
    THING(SetVertexSampler, 3, 1) THING(SetPixelSampler, 3, 1) THING(SetGeometrySampler, 3, 1) \
    THING(SetColorBuffer, COLOR_BUFFER, 1) THING(SetDepthBuffer, DEPTH_BUFFER, 0) THING(CopyColorBufferToScanBuffer, COLOR_BUFFER, 1) \
    THING(ExpandAAColorBuffer, COLOR_BUFFER, 0) THING(ExpandDepthBuffer, DEPTH_BUFFER, 0) \
    UNIFORMS(SetVertexUniformReg) UNIFORMS(SetPixelUniformReg) \
    BORDER(SetVertexSamplerBorderColor) BORDER(SetPixelSamplerBorderColor) BORDER(SetGeometrySamplerBorderColor)

#define OP_A(name, count) OP_##name,
#define OP_B(name, size, count) OP_##name,
#define OP_C(name) OP_##name,
enum { OP_NONE, COMMANDS(OP_A, OP_A, OP_B, OP_C, OP_C)
       OP_SetAlphaTest, OP_ClearColor, OP_ClearDepthStencilEx, OP_ClearBuffersEx, OP_CopySurface, OP_Picture, OP_Shape, OP_COUNT };
