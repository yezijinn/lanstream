#pragma once
// Synthetic test source only. No timestamps, synchronization or changes in
// another process. The real sender continues to capture the desktop.
#include <d3d12.h>

class GpuInterval {
    struct Row { UINT id; UINT64 first, last; };
    struct Slot {
        ComPtr<ID3D11Query> first, last;
        UINT id = 0;
    };
    struct Anchor { int epoch, api; UINT64 lo, hi, gpu, hz, cpu; };
    static constexpr size_t count = 64;
    Slot slots[count];
    ComPtr<ID3D11Query> span;
    ComPtr<ID3D12CommandQueue> calibration;
    std::vector<Row> rows;
    std::vector<Anchor> anchors;
    ID3D11DeviceContext *context = nullptr;
    size_t read = 0, write = 0, saved = 0;
    bool issuing = false;
    template<class T> bool fetch(ID3D11Query *query, T& data) {
        return context->GetData(query, &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    }
    bool drain() {
        while (read < write) {
            auto& slot = slots[read % count];
            Row v{slot.id,0,0};
            if (!fetch(slot.last.Get(),v.last) || !fetch(slot.first.Get(),v.first)) return false;
            rows[saved++] = v;
            ++read;
        }
        return true;
    }
    // Wait only outside the measured loop. D3D12 clock pairs must pass a
    // separate D3D11 send/observe envelope check before any cross-API join.
    bool calibrate(int epoch) {
        for (int i=0; i<16; ++i) {
            UINT64 gpu=0, cpu=0, hz=0;
            if (calibration && SUCCEEDED(calibration->GetTimestampFrequency(&hz)) && hz) {
                const UINT64 lo=qpc();
                if (SUCCEEDED(calibration->GetClockCalibration(&gpu,&cpu)))
                    anchors.push_back({epoch,12,lo,UINT64(qpc()),gpu,hz,cpu});
            }
            context->Begin(span.Get());
            const UINT64 lo=qpc();
            context->End(slots[0].last.Get());
            context->End(span.Get());
            context->Flush();
            const auto limit=GetTickCount64()+150;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
            while (!fetch(slots[0].last.Get(),gpu) || !fetch(span.Get(),d)) {
                if (GetTickCount64()>limit) return false;
                YieldProcessor();
            }
            if (!d.Disjoint && d.Frequency)
                anchors.push_back({epoch,11,lo,UINT64(qpc()),gpu,d.Frequency,0});
        }
        return true;
    }
public:
    bool open(IDXGIAdapter *adapter, ID3D11Device *device, ID3D11DeviceContext *ctx, size_t maxRows=65536) {
        if (!maxRows || maxRows>262144) return false;
        context=ctx;
        ComPtr<ID3D12Device> d12;
        if (SUCCEEDED(D3D12CreateDevice(adapter,D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&d12)))) {
            D3D12_COMMAND_QUEUE_DESC d{};
            d.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
            d12->CreateCommandQueue(&d,IID_PPV_ARGS(&calibration));
        }
        rows.resize(maxRows);
        anchors.reserve(64);
        const D3D11_QUERY_DESC dis{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        const D3D11_QUERY_DESC mark{D3D11_QUERY_TIMESTAMP,0};
        if (FAILED(device->CreateQuery(&dis,&span))) return false;
        for (auto& s : slots) {
            if (FAILED(device->CreateQuery(&mark,&s.first)) ||
                FAILED(device->CreateQuery(&mark,&s.last))) return false;
        }
        if (!calibrate(0)) return false;
        context->Begin(span.Get());
        return true;
    }
    void begin() {
        issuing=write-read<count && write<rows.size();
        if (issuing) context->End(slots[write%count].first.Get());
    }
    void end() {
        if (issuing) context->End(slots[write%count].last.Get());
    }
    void record(UINT id) {
        if (issuing) slots[write++%count].id=id;
        drain();
    }
    bool close() {
        context->End(span.Get());
        context->Flush();
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
        const auto limit=GetTickCount64()+200;
        while (!drain() || !fetch(span.Get(),d)) {
            if (GetTickCount64()>limit) return false;
            YieldProcessor();
        }
        if (d.Disjoint || !d.Frequency || !calibrate(1)) return false;
        FILE* out=nullptr;
        _wfopen_s(&out,L"gpu_clock.csv",L"wbx");
        if (!out) return false;
        fprintf(out,"epoch,api,lo,hi,gpu,hz,cpu\n");
        for (const auto& a:anchors)
            fprintf(out,"%d,%d,%llu,%llu,%llu,%llu,%llu\n",a.epoch,a.api,a.lo,a.hi,a.gpu,a.hz,a.cpu);
        const bool ok=!ferror(out);
        if (fclose(out) || !ok) return false;
        _wfopen_s(&out,L"gpu.csv",L"wbx");
        if (!out) return false;
        fprintf(out,"present,first,last,hz\n");
        for (size_t i=0; i<saved; ++i)
            fprintf(out,"%u,%llu,%llu,%llu\n",rows[i].id,rows[i].first,rows[i].last,d.Frequency);
        const bool complete=!ferror(out) && saved;
        return !fclose(out) && complete;
    }
};