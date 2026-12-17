"""Writes runtime/sig32.inc: how a 32-bit game passes each host-implemented function's arguments (runtime/arm32.c).

Letters, in order: p a 32-bit pointer (made a host address; 0 stays 0), i a 32-bit integer, l a 64-bit integer (an aligned
register pair, or 8 aligned bytes on the stack), a a 64-bit GPU address (as l, made a host address: a 32-bit game gets them
as 32-bit ones - it keeps some in 32-bit fields), f a float, d a double (VFP registers). "=" first: the result is a GPU
address, given back as a 32-bit one. The result always goes back in
r0 (and r1: its upper half), a float one in s0 / d0. Most NVN functions follow their names' patterns; the rest are below.
"""
import os
import re
import sys

NVN = {
    # device
    'nvnDeviceInitialize': 'pp', 'nvnDeviceGetProcAddress': 'pp', 'nvnDeviceGetInteger': 'pip',
    'nvnDeviceGetTextureHandle': 'pii', 'nvnDeviceInstallDebugCallback': 'ppip', 'nvnDeviceGenerateDebugDomainId': 'pp',
    'nvnDeviceRegisterFastClearColor': 'ppi', 'nvnDeviceRegisterFastClearColori': 'ppi', 'nvnDeviceRegisterFastClearColorui': 'ppi',
    'nvnDeviceRegisterFastClearDepth': 'pf', 'nvnDeviceGetTimestampInNanoseconds': 'pp', 'nvnDeviceFinalizeCommandHandle': 'pl',
    'nvnDeviceWalkDebugDatabase': 'pipp',
    # queue
    'nvnQueueBuilderSetQueueMemory': 'ppi', 'nvnQueueBuilderGetCommandMemorySize': 'pp', 'nvnQueueBuilderGetComputeMemorySize': 'pp',
    'nvnQueueBuilderGetControlMemorySize': 'pp', 'nvnQueueBuilderGetCommandFlushThreshold': 'pp', 'nvnQueueGetError': 'pp',
    'nvnQueueSubmitCommands': 'pip', 'nvnQueuePresentTexture': 'ppi', 'nvnQueueFenceSync': 'ppii', 'nvnQueueWaitSync': 'pp',
    # window
    'nvnWindowBuilderSetTextures': 'pip', 'nvnWindowBuilderGetTexture': 'pi', 'nvnWindowAcquireTexture': 'ppp',
    'nvnQueueAcquireTexture': 'ppp',  # (old NVN: the queue acquires from the window)
    'nvnWindowSetCrop': 'piiii', 'nvnWindowGetCrop': 'pp',
    # program
    'nvnProgramSetShaders': 'pip', 'nvnProgramSetShadersExt': 'pip', 'nvnProgramSetSubroutineLinkage': 'pip',
    # memory pools, buffers
    'nvnMemoryPoolBuilderSetStorage': 'ppi', 'nvnMemoryPoolFlushMappedRange': 'pii', 'nvnMemoryPoolInvalidateMappedRange': 'pii',
    'nvnMemoryPoolMapVirtual': 'pip', 'nvnBufferBuilderSetStorage': 'ppii', 'nvnBufferFlushMappedRange': 'pii',
    'nvnBufferInvalidateMappedRange': 'pii',
    'nvnTexturePoolInitialize': 'ppii', 'nvnTexturePoolRegisterTexture': 'pipp', 'nvnTexturePoolRegisterImage': 'pipp',
    'nvnSamplerPoolInitialize': 'ppii', 'nvnSamplerPoolRegisterSampler': 'pip', 'nvnSamplerPoolRegisterSamplerBuilder': 'pip',
    # textures
    'nvnTextureBuilderSetSize2D': 'pii', 'nvnTextureBuilderSetSize3D': 'piii', 'nvnTextureBuilderSetSwizzle': 'piiii',
    'nvnTextureBuilderSetStorage': 'ppi', 'nvnTextureBuilderSetPackagedTextureData': 'pp',
    'nvnTextureBuilderSetPackagedTextureLayout': 'pp', 'nvnTextureBuilderGetSwizzle': 'ppppp',
    'nvnTextureBuilderGetPackagedTextureLayout': 'pp', 'nvnTextureBuilderGetSparseTileLayout': 'pp',
    'nvnTextureViewSetLevels': 'pii', 'nvnTextureViewSetLayers': 'pii', 'nvnTextureViewSetSwizzle': 'piiii',
    'nvnTextureViewGetLevels': 'ppp', 'nvnTextureViewGetLayers': 'ppp', 'nvnTextureViewGetFormat': 'pp',
    'nvnTextureViewGetSwizzle': 'ppppp', 'nvnTextureViewGetDepthStencilMode': 'pp', 'nvnTextureViewGetTarget': 'pp',
    'nvnTextureViewCompare': 'pp', 'nvnTextureGetViewOffset': 'pp', 'nvnTextureGetSwizzle': 'ppppp',
    'nvnTextureGetSparseTileLayout': 'pp', 'nvnTextureWriteTexels': 'pppp', 'nvnTextureWriteTexelsStrided': 'ppppii',
    'nvnTextureReadTexels': 'pppp', 'nvnTextureReadTexelsStrided': 'ppppii', 'nvnTextureFlushTexels': 'ppp',
    'nvnTextureInvalidateTexels': 'ppp', 'nvnTextureCompare': 'pp',
    # samplers
    'nvnSamplerBuilderSetMinMagFilter': 'pii', 'nvnSamplerBuilderSetWrapMode': 'piii', 'nvnSamplerBuilderSetLodClamp': 'pff',
    'nvnSamplerBuilderSetLodBias': 'pf', 'nvnSamplerBuilderSetCompare': 'pii', 'nvnSamplerBuilderSetBorderColor': 'pp',
    'nvnSamplerBuilderSetBorderColori': 'pp', 'nvnSamplerBuilderSetBorderColorui': 'pp', 'nvnSamplerBuilderSetMaxAnisotropy': 'pf',
    'nvnSamplerBuilderSetLodSnap': 'pf', 'nvnSamplerBuilderGetMinMagFilter': 'ppp', 'nvnSamplerBuilderGetWrapMode': 'pppp',
    'nvnSamplerBuilderGetLodClamp': 'ppp', 'nvnSamplerBuilderGetCompare': 'ppp', 'nvnSamplerBuilderGetBorderColor': 'pp',
    'nvnSamplerBuilderGetBorderColori': 'pp', 'nvnSamplerBuilderGetBorderColorui': 'pp',
    'nvnSamplerGetMinMagFilter': 'ppp', 'nvnSamplerGetWrapMode': 'pppp', 'nvnSamplerGetLodClamp': 'ppp',
    'nvnSamplerGetCompare': 'ppp', 'nvnSamplerGetBorderColor': 'pp', 'nvnSamplerGetBorderColori': 'pp',
    'nvnSamplerGetBorderColorui': 'pp', 'nvnSamplerCompare': 'pp',
    # state objects
    'nvnBlendStateSetBlendFunc': 'piiii', 'nvnBlendStateSetBlendEquation': 'pii', 'nvnBlendStateGetBlendFunc': 'ppppp',
    'nvnBlendStateGetBlendEquation': 'ppp', 'nvnColorStateSetBlendEnable': 'pii', 'nvnColorStateGetBlendEnable': 'pi',
    'nvnChannelMaskStateSetChannelMask': 'piiiii', 'nvnChannelMaskStateGetChannelMask': 'pipppp',
    'nvnMultisampleStateGetSampleLocationsGrid': 'ppp', 'nvnMultisampleStateSetSampleLocations': 'piip',
    'nvnDepthStencilStateSetStencilFunc': 'pii', 'nvnDepthStencilStateSetStencilOp': 'piiii',
    'nvnDepthStencilStateGetStencilFunc': 'pi', 'nvnDepthStencilStateGetStencilOp': 'pippp',
    'nvnVertexAttribStateSetFormat': 'pii', 'nvnVertexAttribStateGetFormat': 'ppp',
    # sync, events
    'nvnSyncInitialize': 'pp', 'nvnSyncWait': 'pl', 'nvnSyncCreateGLSync': 'pp', 'nvnSyncInitializeFromFencedGLSync': 'ppp',
    'nvnEventBuilderSetStorage': 'ppi', 'nvnEventBuilderGetStorage': 'pp', 'nvnEventSignal': 'pii',
    'nvnBufferGetAddress': '=p',
    'nvnMemoryPoolGetBufferAddress': '=p',
    'nvnTextureGetTextureAddress': '=p',
    # command buffers
    'nvnCommandBufferInitialize': 'pp', 'nvnCommandBufferSetMemoryCallback': 'pi', 'nvnCommandBufferSetMemoryCallbackData': 'pi',
    'nvnCommandBufferAddCommandMemory': 'ppii', 'nvnCommandBufferAddControlMemory': 'ppi',
    'nvnCommandBufferCallCommands': 'pip', 'nvnCommandBufferCopyCommands': 'pip',
    'nvnCommandBufferBindBlendState': 'pp', 'nvnCommandBufferBindChannelMaskState': 'pp', 'nvnCommandBufferBindColorState': 'pp',
    'nvnCommandBufferBindMultisampleState': 'pp', 'nvnCommandBufferBindPolygonState': 'pp',
    'nvnCommandBufferBindDepthStencilState': 'pp', 'nvnCommandBufferBindVertexAttribState': 'pip',
    'nvnCommandBufferBindVertexStreamState': 'pip', 'nvnCommandBufferBindProgram': 'ppi',
    'nvnCommandBufferBindVertexBuffer': 'piai', 'nvnCommandBufferBindVertexBuffers': 'piip',
    'nvnCommandBufferBindUniformBuffer': 'piiai', 'nvnCommandBufferBindUniformBuffers': 'piiip',
    'nvnCommandBufferBindTransformFeedbackBuffer': 'piai', 'nvnCommandBufferBindTransformFeedbackBuffers': 'piip',
    'nvnCommandBufferBindStorageBuffer': 'piiai', 'nvnCommandBufferBindStorageBuffers': 'piiip',
    'nvnCommandBufferBindTexture': 'piil', 'nvnCommandBufferBindTextures': 'piiip', 'nvnCommandBufferBindImage': 'piil',
    'nvnCommandBufferBindImages': 'piiip', 'nvnCommandBufferBindSeparateTexture': 'piil', 'nvnCommandBufferBindSeparateSampler': 'piil',
    'nvnCommandBufferBindSeparateTextures': 'piiip', 'nvnCommandBufferBindSeparateSamplers': 'piiip',
    'nvnCommandBufferSetInnerTessellationLevels': 'pp', 'nvnCommandBufferSetOuterTessellationLevels': 'pp',
    'nvnCommandBufferSetPrimitiveRestart': 'pii', 'nvnCommandBufferBeginTransformFeedback': 'pa',
    'nvnCommandBufferEndTransformFeedback': 'pa', 'nvnCommandBufferPauseTransformFeedback': 'pa',
    'nvnCommandBufferResumeTransformFeedback': 'pa', 'nvnCommandBufferDrawTransformFeedback': 'pia',
    'nvnCommandBufferDrawArrays': 'piii', 'nvnCommandBufferDrawElements': 'piiia', 'nvnCommandBufferDrawElementsBaseVertex': 'piiiai',
    'nvnCommandBufferDrawArraysInstanced': 'piiiii', 'nvnCommandBufferDrawElementsInstanced': 'piiiaiii',
    'nvnCommandBufferDrawArraysIndirect': 'pia', 'nvnCommandBufferDrawElementsIndirect': 'piiaa',
    'nvnCommandBufferMultiDrawArraysIndirectCount': 'piaaii', 'nvnCommandBufferMultiDrawElementsIndirectCount': 'piiaaaii',
    'nvnCommandBufferClearColor': 'pipi', 'nvnCommandBufferClearColori': 'pipi', 'nvnCommandBufferClearColorui': 'pipi',
    'nvnCommandBufferClearDepthStencil': 'pfiii', 'nvnCommandBufferDispatchCompute': 'piii',
    'nvnCommandBufferDispatchComputeIndirect': 'pa', 'nvnCommandBufferSetViewport': 'piiii', 'nvnCommandBufferSetViewports': 'piip',
    'nvnCommandBufferSetViewportSwizzles': 'piip', 'nvnCommandBufferSetScissor': 'piiii', 'nvnCommandBufferSetScissors': 'piip',
    'nvnCommandBufferSetDepthRange': 'pff', 'nvnCommandBufferSetDepthBounds': 'piff', 'nvnCommandBufferSetDepthRanges': 'piip',
    'nvnCommandBufferSetTiledCacheTileSize': 'pii', 'nvnCommandBufferSetStencilValueMask': 'pii',
    'nvnCommandBufferSetStencilMask': 'pii', 'nvnCommandBufferSetStencilRef': 'pii', 'nvnCommandBufferSetBlendColor': 'pp',
    'nvnCommandBufferSetPointSize': 'pf', 'nvnCommandBufferSetLineWidth': 'pf', 'nvnCommandBufferSetPolygonOffsetClamp': 'pfff',
    'nvnCommandBufferSetAlphaRef': 'pf', 'nvnCommandBufferSetConservativeRasterDilate': 'pf',
    'nvnCommandBufferSetSubpixelPrecisionBias': 'pii', 'nvnCommandBufferCopyBufferToTexture': 'papppi',
    'nvnCommandBufferCopyTextureToBuffer': 'ppppai'.replace('і', 'i'), 'nvnCommandBufferCopyTextureToTexture': 'pppppppi',
    'nvnCommandBufferCopyBufferToBuffer': 'paaii', 'nvnCommandBufferClearBuffer': 'paii',
    'nvnCommandBufferClearTexture': 'pppppi', 'nvnCommandBufferClearTexturei': 'pppppi', 'nvnCommandBufferClearTextureui': 'pppppi',
    'nvnCommandBufferUpdateUniformBuffer': 'paiiip', 'nvnCommandBufferReportCounter': 'pia', 'nvnCommandBufferReportValue': 'pia',
    'nvnCommandBufferSetRenderEnableConditional': 'pia', 'nvnCommandBufferSetRenderTargets': 'pipppp',
    'nvnCommandBufferDownsample': 'ppp', 'nvnCommandBufferTiledDownsample': 'ppp', 'nvnCommandBufferDownsampleTextureView': 'ppppp',
    'nvnCommandBufferTiledDownsampleTextureView': 'ppppp', 'nvnCommandBufferWaitSync': 'pp', 'nvnCommandBufferFenceSync': 'ppii',
    'nvnCommandBufferSetTexturePool': 'pp', 'nvnCommandBufferSetSamplerPool': 'pp', 'nvnCommandBufferSetShaderScratchMemory': 'ppii',
    'nvnCommandBufferSaveZCullData': 'pai', 'nvnCommandBufferRestoreZCullData': 'pai', 'nvnCommandBufferDrawTexture': 'plpp',
    'nvnCommandBufferSetProgramSubroutines': 'ppiiip', 'nvnCommandBufferBindCoverageModulationTable': 'pip',
    'nvnCommandBufferSetColorReductionThresholds': 'pip', 'nvnCommandBufferPushDebugGroupStatic': 'pip',
    'nvnCommandBufferPushDebugGroupDynamic': 'pip', 'nvnCommandBufferPushDebugGroup': 'pp',
    'nvnCommandBufferInsertDebugMarkerStatic': 'pip', 'nvnCommandBufferInsertDebugMarkerDynamic': 'pip',
    'nvnCommandBufferInsertDebugMarker': 'pp', 'nvnCommandBufferWaitEvent': 'ppii', 'nvnCommandBufferSignalEvent': 'ppiiii',
    'nvnCommandBufferSetStencilCullCriteria': 'piii', 'nvnCommandBufferSetCopyRowStride': 'pi', 'nvnCommandBufferSetCopyImageStride': 'pi',
}
# others the runtime implements (Pikmin 3's imports): nn::vi, nn::hid, nn::time, nn::pl, nv::
OTHER = {
    'nvnBootstrapLoader': 'p', 'nvnDeviceGetProcAddress': 'pp',
    '_ZN2nn2vi10InitializeEv': '', '_ZN2nn2vi8FinalizeEv': '', '_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE': 'p',
    '_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE': 'p', '_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE': 'pp',
    '_ZN2nn2vi12DestroyLayerEPNS0_5LayerE': 'p', '_ZN2nn2vi12SetLayerCropEPNS0_5LayerEiiii': 'piiii',
    '_ZN2nn2vi19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE': 'pi',
    '_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE': 'pp',
    '_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE': 'pp',
    '_ZN2nv16FinalizeGraphicsEv': '',
    '_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE': 'p',
    '_ZN2nn2os13GetSystemTickEv': 'p',  # (its Tick goes to memory)
    '_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE': 'i', '_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE': 'i',
    '_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE': 'i',
    '_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj': 'pp', '_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj': 'pp',
    '_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyLeftStateERKj': 'pp', '_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj': 'pp',
    '_ZN2nn3hid12GetNpadStateEPNS0_17NpadJoyRightStateERKj': 'pp', '_ZN2nn3hid15GetNpadStyleSetERKj': 'p',
    '_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj': 'pip', '_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj': 'pip',
    '_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj': 'pip', '_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj': 'pip',
    '_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj': 'pip',
    '_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE': 'ppi',
    '_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE': 'pp',
    '_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE': 'p',
    '_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE': 'pipi',
    '_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE': 'pp',
    '_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE': 'pipi',
    '_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE': 'p',
    '_ZN2nn3hid25SetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleERKNS0_22GyroscopeZeroDriftModeE': 'pp',
    '_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE': 'pp',
    '_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE': 'pip',
    '_ZN2nn3hid21IsSixAxisSensorAtRestERKNS0_19SixAxisSensorHandleE': 'p',
    # movie:: (runtime/hle/movie.c): the functions the game calls, and its objects' vtable slots
    '_ZN5movie12SetAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_': 'pppp', '_ZN5movie17GetThreadPriorityEv': '',
    '_ZN5movie6BufferC1Ev': 'p', '_ZN5movie6BufferD1Ev': 'p', '_ZN5movie6Buffer18SetDataAndCapacityEPvj': 'ppi',
    '_ZN5movie6Buffer8SetRangeEii': 'pii',
    '_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi': 'piiii',
    '_ZN5movie9ExtractorC1ENS_13ContainerTypeENS_9CacheSizeE': 'pii',
    '_ZN5movie9MediaData5ClearEv': 'p', '_ZN5movie9MediaDataC1Ev': 'p', '_ZN5movie9MediaDataD1Ev': 'p',
    '_ZNK5movie6Buffer4SizeEv': 'p', '_ZNK5movie6Buffer6OffsetEv': 'p', '_ZNK5movie9MediaData10FindStringEPKcPS2_': 'ppp',
    '_ZNK5movie9MediaData8FindRectEPKcPiS3_S3_S3_': 'pppppp', '_ZNK5movie9MediaData9FindInt32EPKcPi': 'ppp',
}
# Extractor: D2, D0, SetDataSource(path), SetDataSource(data, size), GetTrackCount(int*), GetTrackConfiguration(int,
# MediaData*), SelectTrack(int), UnselectTrack(int), SeekTo(long long), GetTrackIndexForAvailableData(unsigned*), Read(Buffer*),
# Advance, GetSampleTime(long long*), GetSampleMetaData(MediaData*), GetBufferedRange(long long*, long long*),
# SetDataSource(ClientStreamReader*, path)
for i, sg in enumerate(['p', 'p', 'pp', 'ppi', 'pp', 'pip', 'pi', 'pi', 'pl', 'pp', 'pp', 'p', 'pp', 'pp', 'ppp', 'ppp']):
    OTHER[f'<Extractor slot {i}>'] = sg
# Decoder: D2, D0, Configure(MediaData*), RegisterClientEvents(DecoderEvents*), GetOutputFormat(MediaData*), Start, Stop,
# Reset, Flush, AcquireInputBufferIndex(int*, int*), GetInputBuffer(int, Buffer*), SendInputBufferForDecode(int, int, int,
# long long, unsigned), AcquireOutputBufferIndex(int*, long long*, unsigned*, int*), GetOutputBuffer(int, Buffer*),
# GetOutputBufferSize(int*, int*), ReleaseOutputBufferIndex(int), GetLastError, GetOutputBuffer(int, Buffer*, MediaData*),
# GetOutputBufferFormat(int, MediaData*)
for i, sg in enumerate(['p', 'p', 'pp', 'pp', 'pp', 'p', 'p', 'p', 'p', 'ppp', 'pip', 'piiili', 'ppppp', 'pip', 'ppp', 'pi',
                        'p', 'pipp', 'pip']):
    OTHER[f'<Decoder slot {i}>'] = sg


def nvn_default(n):
    """by the name: an object's Initialize (it, its builder or device), Set<thing>(it, value), Get<thing>(it), ..."""
    if n.endswith('SetDebugLabel'): return 'pp'
    if n.endswith('Initialize'): return 'pp'
    if re.search(r'(Finalize|SetDefaults|BeginRecording|EndRecording|IsRecording|Flush|Finish|Map|ResolveDepthBuffer|'
                 r'DiscardDepthStencil|PopDebugGroup|ResetMemoryUsageCounts|GetValue|ApplyDeferredFinalizes)$', n): return 'p'
    if re.search(r'Builder(SetDevice)$', n) or n.endswith('SetNativeWindow'): return 'pp'
    if re.search(r'(Get|Is)[A-Za-z0-9]*$', n) and not re.search(r'Get[A-Za-z]*(Handle)$', n): return 'p'
    if re.search(r'Get[A-Za-z]*Handle$', n): return 'pi'  # (texel fetch, image, separate texture / sampler handles)
    return 'pi'  # Set / Bind / Discard ... one value


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    names = set()
    for f in ('runtime/nvn/objects.c', 'runtime/nvn/cmdbuf.c'):
        s = open(os.path.join(root, f), encoding='utf8').read()
        names |= set(re.findall(r'\bNVN\((nvn\w+)\)', s)) | set(re.findall(r'\bPLAIN\((nvn\w+),', s))
    out = ['// how a 32-bit game passes each host function\'s arguments: tools/sig32.py writes this file\n']
    for n in sorted(names):
        out.append(f'{{"{n}", "{NVN.get(n, nvn_default(n))}"}},\n')
    for n, s in OTHER.items():
        out.append(f'{{"{n}", "{s}"}},\n')
    unknown = sorted(set(NVN) - names)
    if unknown: print('not implemented here:', unknown, file=sys.stderr)
    open(os.path.join(root, 'runtime', 'sig32.inc'), 'w', newline='\n').write(''.join(out))
    print(f'{len(out) - 1} functions', file=sys.stderr)


if __name__ == '__main__':
    main()
