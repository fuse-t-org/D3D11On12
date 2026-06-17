// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.
#include "pch.hpp"
#include "SwapChainHelper.hpp"

#include "../../../umd/scorpi_umd_log.h"

namespace D3D11On12
{
    HRESULT APIENTRY Device::Present(DXGI_DDI_ARG_PRESENT* pArgs)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        Device *pDevice = Device::CastFrom(pArgs->hDevice);

        Dbg(
            "D3D11On12 Present: device=%p surface=%p dst=%p dxgiContext=%p flipInterval=%u\n",
            pDevice,
            reinterpret_cast<void*>(pArgs->hSurfaceToPresent),
            reinterpret_cast<void*>(pArgs->hDstResource),
            pArgs->pDXGIContext,
            pArgs->FlipInterval);

        pDevice->GetBatchedContext().EmplaceBatchExtension<PresentExtensionData>(&pDevice->m_PresentExt, pArgs);
        pDevice->GetBatchedContext().SubmitBatch();
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(S_OK);
    }

    HRESULT APIENTRY Device::Present1(DXGI1_6_1_DDI_ARG_PRESENT* pArgs)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        Device *pDevice = Device::CastFrom(pArgs->hDevice);

        assert(pArgs->pDirtyRects == nullptr && pArgs->DirtyRects == 0);
        Dbg(
            "D3D11On12 Present1: device=%p surfaces=%u dst=%p dxgiContext=%p flipInterval=%u\n",
            pDevice,
            pArgs->SurfacesToPresent,
            pArgs->hDstResource,
            pArgs->pDXGIContext,
            pArgs->FlipInterval);
        
        pDevice->GetBatchedContext().EmplaceBatchExtension<PresentExtensionData>(&pDevice->m_PresentExt, pArgs);
        pDevice->GetBatchedContext().SubmitBatch();
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(S_OK);
    }

    HRESULT APIENTRY Device::SetDisplayMode(DXGI_DDI_ARG_SETDISPLAYMODE* pArgs)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        Device* pDevice = Device::CastFrom(pArgs->hDevice);
        Resource* pResource = Resource::CastFrom(pArgs->hResource);
        const D3DKMT_HANDLE allocation =
            pResource != nullptr ? pResource->RuntimeAllocation() : 0;
        HRESULT hr = S_OK;

        Dbg(
            "D3D11On12 SetDisplayMode: device=%p resource=%p allocation=0x%08x "
            "sub=%u callbacks=%p setDisplayModeCb=%p\n",
            pDevice,
            pResource,
            allocation,
            pArgs->SubResourceIndex,
            pDevice != nullptr ? pDevice->m_pKTCallbacks : nullptr,
            pDevice != nullptr && pDevice->m_pKTCallbacks != nullptr ?
                pDevice->m_pKTCallbacks->pfnSetDisplayModeCb : nullptr);

        if (pDevice == nullptr ||
            pResource == nullptr ||
            allocation == 0 ||
            pDevice->m_pKTCallbacks == nullptr ||
            pDevice->m_pKTCallbacks->pfnSetDisplayModeCb == nullptr)
        {
            hr = E_FAIL;
        }
        else if (pArgs->SubResourceIndex != 0)
        {
            hr = E_NOTIMPL;
        }
        else
        {
            D3DDDICB_SETDISPLAYMODE setDisplayMode = {};
            setDisplayMode.hPrimaryAllocation = allocation;
            hr = pDevice->m_pKTCallbacks->pfnSetDisplayModeCb(
                pDevice->m_hRTDevice.handle,
                &setDisplayMode);
            if (SUCCEEDED(hr))
            {
                pResource->m_VidPnSourceId = 0;
            }

            Dbg(
                "D3D11On12 SetDisplayMode: callback status=0x%08x "
                "allocation=0x%08x privateFormat=0x%08x\n",
                hr,
                allocation,
                setDisplayMode.PrivateDriverFormatAttribute);
        }
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(hr);
    }

    Device::PresentExtensionData::PresentExtensionData(DXGI_DDI_ARG_PRESENT const* pArgs)
        : SrcSurfaceCount(1)
        , FlipInterval(pArgs->FlipInterval)
        , pDest(Resource::CastFrom(pArgs->hDstResource))
        , pDXGIContext(pArgs->pDXGIContext)
        , VidPnSourceId(D3DDDI_ID_UNINITIALIZED)
    {
        PresentSurface* pSrcSurfaces = GetPresentSurfaces();
        pSrcSurfaces[0].m_pResource = Resource::CastFrom(pArgs->hSurfaceToPresent);
        pSrcSurfaces[0].m_subresource = pArgs->SrcSubResourceIndex;
        if (pSrcSurfaces[0].m_pResource != nullptr)
        {
            VidPnSourceId = Resource::CastFrom(pArgs->hSurfaceToPresent)->m_VidPnSourceId;
        }
    }

    Device::PresentExtensionData::PresentExtensionData(DXGI1_6_1_DDI_ARG_PRESENT const* pArgs)
        : SrcSurfaceCount(pArgs->SurfacesToPresent)
        , FlipInterval(pArgs->FlipInterval)
        , pDest(Resource::CastFrom(pArgs->hDstResource))
        , pDXGIContext(pArgs->pDXGIContext)
        , VidPnSourceId(D3DDDI_ID_UNINITIALIZED)
    {
        PresentSurface* pSrcSurfaces = GetPresentSurfaces();
        for (UINT i = 0; i < SrcSurfaceCount; ++i)
        {
            pSrcSurfaces[i].m_pResource = Resource::CastFrom(pArgs->phSurfacesToPresent[i].hSurface);
            pSrcSurfaces[i].m_subresource = pArgs->phSurfacesToPresent[i].SubResourceIndex;
        }
        if (SrcSurfaceCount > 0)
        {
            VidPnSourceId = Resource::CastFrom(pArgs->phSurfacesToPresent[0].hSurface)->m_VidPnSourceId;
        }
    }

    size_t Device::PresentExtensionData::GetExtensionSize(DXGI_DDI_ARG_PRESENT const*)
    {
        return sizeof(PresentExtensionData) + sizeof(D3D12TranslationLayer::PresentSurface);
    }

    size_t Device::PresentExtensionData::GetExtensionSize(DXGI1_6_1_DDI_ARG_PRESENT const* pArgs)
    {
        return sizeof(PresentExtensionData) + sizeof(D3D12TranslationLayer::PresentSurface) * pArgs->SurfacesToPresent;
    }

    HRESULT Device::EnsurePresentContext(_Out_ HANDLE* pContext) noexcept
    {
        if (pContext == nullptr)
        {
            return E_INVALIDARG;
        }
        if (m_hPresentContext != nullptr)
        {
            *pContext = m_hPresentContext;
            return S_OK;
        }
        if (m_pKTCallbacks == nullptr || m_pKTCallbacks->pfnCreateContextCb == nullptr)
        {
            return E_FAIL;
        }

        D3DDDICB_CREATECONTEXT context = {};
        context.NodeOrdinal = 0;
        context.EngineAffinity = 0;
        HRESULT hr = m_pKTCallbacks->pfnCreateContextCb(m_hRTDevice.handle, &context);
        if (FAILED(hr))
        {
            return hr;
        }

        m_hPresentContext = context.hContext;
        *pContext = m_hPresentContext;
        return S_OK;
    }

    void Device::DestroyPresentContext() noexcept
    {
        if (m_hPresentContext == nullptr ||
            m_pKTCallbacks == nullptr ||
            m_pKTCallbacks->pfnDestroyContextCb == nullptr)
        {
            return;
        }

        D3DDDICB_DESTROYCONTEXT context = {};
        context.hContext = m_hPresentContext;
        (void)m_pKTCallbacks->pfnDestroyContextCb(m_hRTDevice.handle, &context);
        m_hPresentContext = nullptr;
    }

    void Device::PresentExtension::Dispatch(D3D12TranslationLayer::ImmediateContext& ImmCtx, const void* pData, size_t)
    {
        m_Device->m_pPresentArgs = reinterpret_cast<PresentExtensionData const*>(pData);
        DXGIDDICB_PRESENT CBArgs = {};
        if (m_Device->m_pPresentArgs->SrcSurfaceCount == 0)
        {
            ThrowFailure(E_INVALIDARG);
        }

        PresentSurface const* pSrcSurface = m_Device->m_pPresentArgs->GetPresentSurfaces();
        Resource* pSrcResource = static_cast<Resource*>(pSrcSurface[0].m_pResource);
        if (pSrcResource == nullptr || pSrcResource->RuntimeAllocation() == 0)
        {
            ThrowFailure(E_INVALIDARG);
        }

        CBArgs.hSrcAllocation = pSrcResource->RuntimeAllocation();
        if (m_Device->m_pPresentArgs->pDest != nullptr)
        {
            CBArgs.hDstAllocation = m_Device->m_pPresentArgs->pDest->RuntimeAllocation();
        }
        CBArgs.pDXGIContext = m_Device->m_pPresentArgs->pDXGIContext;
        ThrowFailure(m_Device->EnsurePresentContext(&CBArgs.hContext));
        ImmCtx.Flush(D3D12TranslationLayer::COMMAND_LIST_TYPE_ALL_MASK);
        HRESULT presentHr = (*m_Device->m_pDXGICallbacks->pfnPresentCb)(m_Device->m_hRTDevice.handle, &CBArgs);
        ThrowFailure(presentHr);

        auto presentResourceCb = m_Device->GetAdapter()->m_Callbacks2.PresentResourceCB;
        if (presentResourceCb != nullptr)
        {
            ID3D12Resource* underlyingResource = nullptr;
            UINT width = 0;
            UINT height = 0;
            UINT format = 0;
            auto immediateResource = pSrcResource->ImmediateResource();
            if (immediateResource != nullptr && immediateResource->AppDesc() != nullptr)
            {
                auto appDesc = immediateResource->AppDesc();
                underlyingResource = immediateResource->GetUnderlyingResource();
                width = static_cast<UINT>(std::min<UINT64>(appDesc->Width(), UINT_MAX));
                height = appDesc->Height();
                format = static_cast<UINT>(appDesc->Format());
            }
            (void)presentResourceCb(
                m_Device->m_hRTDevice.handle,
                underlyingResource,
                0,
                CBArgs.hSrcAllocation,
                width,
                height,
                format,
                m_Device->m_pPresentArgs->VidPnSourceId);
        }
    }

    void Device::SyncTokenExtension::Dispatch(D3D12TranslationLayer::ImmediateContext& ImmCtx, const void* pData, size_t)
    {
        ImmCtx.Flush(D3D12TranslationLayer::COMMAND_LIST_TYPE_ALL_MASK);
        SyncTokenExtensionData data = *reinterpret_cast<SyncTokenExtensionData const*>(pData);
        D3DDDICB_SYNCTOKEN SyncTokenCB = {};
        SyncTokenCB.hSyncToken = data.hSyncToken;
        (m_Device->m_pKTCallbacks->*m_pCallback)(m_Device->m_hRTDevice.handle, &SyncTokenCB);
        if (data.sharingContractPresentResource)
        {
            m_Device->GetImmediateContextNoFlush().SharingContractPresent(data.sharingContractPresentResource->ImmediateResource());
        }
    }

    HRESULT APIENTRY Device::Blt(DXGI_DDI_ARG_BLT* pArgs)
    {
        D3D11on12_DDI_ENTRYPOINT_START();

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT& SrcSubresourceDesc =
            Resource::CastFromAndGetImmediateResource(pArgs->hSrcResource)->GetSubresourcePlacement(pArgs->SrcSubresource);

        DXGI_DDI_ARG_BLT1 Args1 =
        {
            pArgs->hDevice,
            pArgs->hDstResource,
            pArgs->DstSubresource,
            pArgs->DstLeft,
            pArgs->DstTop,
            pArgs->DstRight,
            pArgs->DstBottom,
            pArgs->hSrcResource,
            pArgs->SrcSubresource,
            0, //SrcRect.left,
            0, //SrcRect.top,
            SrcSubresourceDesc.Footprint.Width, //SrcRect.right,
            SrcSubresourceDesc.Footprint.Height, //SrcRect.bottom,
            pArgs->Flags,
            pArgs->Rotate,
        };

        HRESULT hr = BltImpl(&Args1);
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(hr);
    }

    HRESULT APIENTRY Device::Blt1(DXGI_DDI_ARG_BLT1* pArgs)
    {
        D3D11on12_DDI_ENTRYPOINT_START();

        HRESULT hr = BltImpl(pArgs);
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(hr);
    }

    HRESULT APIENTRY Device::RotateResourceIdentities(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES* pArgs)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        Device *pDevice = Device::CastFrom(pArgs->hDevice);

        // TODO: Consider making RRI an extension so we can emplace in a batch directly from the DDI args
        // without having to allocate an intermediate array.
        std::vector<D3D12TranslationLayer::Resource*> pUnderlying(pArgs->Resources);

        for (size_t i = 0; i < pArgs->Resources; i++)
        {
            pUnderlying[i] = Resource::CastFromAndGetImmediateResource(pArgs->pResources[i]);
        }

        pDevice->GetBatchedContext().RotateResourceIdentities(pUnderlying.data(), pArgs->Resources);
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(S_OK);
    }

    HRESULT APIENTRY Device::ResolveSharedResource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE* pArgs)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        Device *pDevice = Device::CastFrom(pArgs->hDevice);

        HRESULT hr = pDevice->FlushBatchAndGetImmediateContext().ResolveSharedResource(Resource::CastFromAndGetImmediateResource(pArgs->hResource));
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(hr);
    }

    HRESULT APIENTRY Device::TrimResidencySet(DXGI_DDI_ARG_TRIMRESIDENCYSET* /*pArgs*/)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(S_OK);
    }

    HRESULT APIENTRY Device::SetResourcePriority(DXGI_DDI_ARG_SETRESOURCEPRIORITY* /*pArgs*/)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(S_OK);
    }

    HRESULT APIENTRY Device::QueryResourceResidency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY* /*pArgs*/)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(S_OK);
    }

    HRESULT APIENTRY Device::CheckMultiplaneOverlayColorSpaceSupport(DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT* pArgs)
    {
        D3D11on12_DDI_ENTRYPOINT_START();

        pArgs->Supported = FALSE;

        D3D12TranslationLayer::ImmediateContext& Context = Device::CastFrom(pArgs->hDevice)->GetImmediateContextNoFlush();

        if (Context.IsXbox())
        {
            switch (pArgs->Format)
            {
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R10G10B10A2_UNORM:
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                switch (pArgs->ColorSpace)
                {
                case D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709:
                case D3DDDI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709:
                case D3DDDI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020:
                case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709:
                case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020:
                case D3DDDI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:
                case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020:
                case D3DDDI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020:
                case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_TOPLEFT_P2020:
                case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G2084_TOPLEFT_P2020:
                case D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020:
                    pArgs->Supported = TRUE;
                    break;
                }
                break;
            }
        }

        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(S_OK);
    }

    HRESULT APIENTRY Device::PresentMultiplaneOverlay1(DXGI1_6_1_DDI_ARG_PRESENTMULTIPLANEOVERLAY* /*pArgs*/)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(S_OK);
    }

    HRESULT Device::BltImpl(DXGI_DDI_ARG_BLT1* pArgs)
    {
        D3D12TranslationLayer::ImmediateContext& Context = Device::CastFrom(pArgs->hDevice)->FlushBatchAndGetImmediateContext();

        // TODO: Rotation?
        assert(pArgs->Rotate == DXGI_DDI_MODE_ROTATION_IDENTITY);
        RECT DstRect = { (LONG)pArgs->DstLeft, (LONG)pArgs->DstTop, (LONG)pArgs->DstRight, (LONG)pArgs->DstBottom };
        RECT SrcRect = { (LONG)pArgs->SrcLeft, (LONG)pArgs->SrcTop, (LONG)pArgs->SrcRight, (LONG)pArgs->SrcBottom };
        Context.m_BlitHelper.Blit(
            Resource::CastFromAndGetImmediateResource(pArgs->hSrcResource),
            pArgs->SrcSubresource,
            SrcRect,
            Resource::CastFromAndGetImmediateResource(pArgs->hDstResource),
            pArgs->DstSubresource,
            DstRect,
            true,
            false);

        return S_OK;
    }

    STDMETHODIMP Device::Present(D3DKMT_PRESENT* pKMTPresent) noexcept
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        auto pArgs = m_pPresentArgs;
        m_pPresentArgs = nullptr;
        D3D12TranslationLayer::ImmediateContext& immCtx = GetImmediateContextNoFlush();
        HRESULT hr = E_FAIL;
        if (GetAdapter()->m_bSupportsNewPresentPath)
        {
            // There's a rather convoluted sequence of events here. Flow of exectuion is as follows:
            // 1. D3D12TranslationLayer::ImmediateContext::Present
            // 2. D3D11On12 forwardToPresent11On12CB lambda (few lines below here)
            // 3. D3D11::Present11On12CB
            // 4. D3D11on12::Device::CloseAndSubmitGraphicsCommandListForPresent
            // 6. D3D12TranslationLayer::ImediateContext::CloseAndSubmitGraphicsCommandListForPresent
            // 7. (return back to D3D11)
            // 8. D3D11On12::PreExecuteCommandQueueCommand
            // 9. D3D11 executes command
            // 10. D3D11On12::PostExecuteCommandQueueCommand
            // We also need to do some conversion between 11on12 and translationlayer resource types between boundaries
            try
            {
                D3D12TranslationLayer::Resource* pDst = pArgs->pDest ? pArgs->pDest->ImmediateResource() : nullptr;

                bool bDoNotSequence = pKMTPresent->Flags.FlipDoNotFlip
                    || (pKMTPresent->Flags.RedirectedFlip
                        && pKMTPresent->PresentHistoryToken.Model == D3DKMT_PM_REDIRECTED_FLIP
                        && pKMTPresent->PresentHistoryToken.Token.Flip.Flags.IndependentFlipDoNotFlip);
                
                auto forwardToPresent11On12CB = [adapter=GetAdapter(), rtDeviceHandle=GetRTDeviceHandle().handle, pArgs]
                (D3D12TranslationLayer::PresentCBArgs& args) {
                    Present11On12CBArgs cbArgs = {};
                    cbArgs.flipInterval = args.flipInterval;
                    cbArgs.pSrcSurfaces = pArgs->GetPresentSurfaces();
                    cbArgs.numSrcSurfaces = args.numSrcSurfaces;
                    cbArgs.pDest = pArgs->pDest;
                    cbArgs.pGraphicsCommandList = args.pGraphicsCommandList;
                    cbArgs.pGraphicsCommandQueue = args.pGraphicsCommandQueue;
                    cbArgs.pKMTPresent = args.pKMTPresent;
                    cbArgs.vidPnSourceId = args.vidPnSourceId;
                    return (*adapter->m_Callbacks2.Present11On12CB)(rtDeviceHandle, &cbArgs);
                };

                m_d3d12tlPresentSurfaces.clear();
                for (UINT i = 0; i < pArgs->SrcSurfaceCount; i++)
                {
                    auto presentSurface = pArgs->GetPresentSurfaces()[i];
                    auto resource = static_cast<Resource*>(presentSurface.m_pResource);
                    D3D12TranslationLayer::PresentSurface surface = D3D12TranslationLayer::PresentSurface(resource->ImmediateResource(), presentSurface.m_subresource);
                    m_d3d12tlPresentSurfaces.push_back(surface);
                }

                immCtx.Present(
                    m_d3d12tlPresentSurfaces.data(),
                    pArgs->SrcSurfaceCount,
                    pDst,
                    pArgs->FlipInterval,
                    pArgs->VidPnSourceId,
                    pKMTPresent,
                    bDoNotSequence,
                    forwardToPresent11On12CB);
                hr = S_OK;
            }
            catch (_com_error& hrEx)
            {
                hr = hrEx.Error();
            }
            catch (std::bad_alloc&)
            {
                hr = E_OUTOFMEMORY;
            }
            
        }
        else
        {
            // fallback to old present path
            std::lock_guard lock(m_SwapChainManagerMutex);

            if (!m_SwapChainManager)
            {
                m_SwapChainManager = std::make_shared<D3D12TranslationLayer::SwapChainManager>(immCtx);
            }
            auto resource = static_cast<Resource*>(pArgs->GetPresentSurfaces()[0].m_pResource);
            D3D12TranslationLayer::Resource* pSrc = resource->ImmediateResource();
            auto pSwapChain = m_SwapChainManager->GetSwapChainForWindow(pKMTPresent->hWindow, *pSrc);
            auto swapChainHelper = D3D12TranslationLayer::SwapChainHelper(pSwapChain);
            immCtx.m_MaxFrameLatencyHelper.WaitForMaximumFrameLatency();

            hr = swapChainHelper.StandardPresent(immCtx, pKMTPresent, *pSrc);
        }
        
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(hr);
    }

    STDMETHODIMP_(void) Device::SetMaximumFrameLatency(UINT MaxFrameLatency) noexcept
    {
        UNREFERENCED_PARAMETER(MaxFrameLatency);
        D3D11on12_DDI_ENTRYPOINT_START();
        std::lock_guard lock(m_SwapChainManagerMutex);
        if (!m_SwapChainManager)
        {
            m_SwapChainManager = std::make_shared<D3D12TranslationLayer::SwapChainManager>(GetImmediateContextNoFlush());
        }
        GetImmediateContextNoFlush().m_MaxFrameLatencyHelper.SetMaximumFrameLatency(MaxFrameLatency);
        CLOSE_TRYCATCH_AND_STORE_HRESULT(S_OK);
    }

    STDMETHODIMP_(bool) Device::IsMaximumFrameLatencyReached() noexcept
    {
        bool ret = false;
        D3D11on12_DDI_ENTRYPOINT_START();
        std::lock_guard lock(m_SwapChainManagerMutex);
        D3D12TranslationLayer::ImmediateContext& immCtx = GetImmediateContextNoFlush();
        if (!m_SwapChainManager)
        {
            m_SwapChainManager = std::make_shared<D3D12TranslationLayer::SwapChainManager>(immCtx);
        }
        ret = immCtx.m_MaxFrameLatencyHelper.IsMaximumFrameLatencyReached();
        CLOSE_TRYCATCH_AND_STORE_HRESULT(S_OK);
        return ret;
    }

    STDMETHODIMP_(HRESULT __stdcall) Device::CloseAndSubmitGraphicsCommandListForPresent(BOOL commandsAdded,
        _In_reads_(numSrcSurfaces) const PresentSurface* pSrcSurfaces,
        UINT numSrcSurfaces,
        _In_opt_ ID3D11On12DDIResource* pDest,
        _In_ D3DKMT_PRESENT* pKMTPresent)
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        D3D12TranslationLayer::ImmediateContext& immediateContext = GetImmediateContextNoFlush();
        m_d3d12tlPresentSurfaces.clear();
        for (UINT i = 0; i < numSrcSurfaces; i++)
        {
            auto presentSurface = pSrcSurfaces[i];
            auto resource = static_cast<Resource*>(presentSurface.m_pResource);
            D3D12TranslationLayer::PresentSurface surface = D3D12TranslationLayer::PresentSurface(resource->ImmediateResource(), presentSurface.m_subresource);
            m_d3d12tlPresentSurfaces.push_back(surface);
        }

        D3D12TranslationLayer::Resource* pD3d12tlDestResource = nullptr;
        if (pDest)
        {
            pD3d12tlDestResource = static_cast<Resource*>(pDest)->ImmediateResource();
        }
        HRESULT hr = immediateContext.CloseAndSubmitGraphicsCommandListForPresent(
            commandsAdded,
            m_d3d12tlPresentSurfaces.data(),
            numSrcSurfaces,
            pD3d12tlDestResource,
            pKMTPresent);
        D3D11on12_DDI_ENTRYPOINT_END_AND_RETURN_HR(hr);
    }

    void Device::AcquireResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE, HANDLE hSyncToken) noexcept
    {
        auto pThis = CastFrom(hDevice);
        SyncTokenExtensionData data;
        data.hSyncToken = hSyncToken;
        data.sharingContractPresentResource = nullptr;
        pThis->GetBatchedContext().BatchExtension(&pThis->m_AcquireResourceExt, data);
    }

    void Device::ReleaseResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE resource, HANDLE hSyncToken) noexcept
    {
        auto pThis = CastFrom(hDevice);
        Resource* d3d11on12DDIResource = Resource::CastFrom(resource);
        SyncTokenExtensionData data;
        data.hSyncToken = hSyncToken;
        data.sharingContractPresentResource = d3d11on12DDIResource;
        pThis->GetBatchedContext().BatchExtension(&pThis->m_ReleaseResourceExt, data);
        pThis->GetBatchedContext().SubmitBatch();
    }

    void Device::QueryScanoutCaps(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, D3DDDI_VIDEO_PRESENT_SOURCE_ID, UINT, D3DWDDM2_6DDI_SCANOUT_FLAGS* pFlags) noexcept
    {
        *pFlags = D3DWDDM2_6DDI_SCANOUT_FLAGS(0);
    }

    void Device::PrepareScanoutTransformation(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, D3DDDI_VIDEO_PRESENT_SOURCE_ID, UINT, RECT*) noexcept
    {
        // Do nothing
    }

    STDMETHODIMP_(void) Device::SharingContractPresent(_In_ ID3D11On12DDIResource* pResource) noexcept
    {
        D3D11on12_DDI_ENTRYPOINT_START();
        auto& Context = FlushBatchAndGetImmediateContext();
        Context.SharingContractPresent(static_cast<Resource*>(pResource)->ImmediateResource());
        CLOSE_TRYCATCH_AND_STORE_HRESULT(S_OK);
    }
}
