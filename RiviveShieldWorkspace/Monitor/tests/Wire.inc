class SampleCapture final : public PacketCapture {
public:
    Status open(const CaptureConfiguration&) override { return std::monostate{}; }
    Result<std::size_t> readBatch(std::size_t limit, const PacketSink& sink, Deadline) override {
        std::size_t count = 0;
        while (!frames.empty() && count < limit) {
            const auto& bytes = frames.front();
            if (read == loseAt) lost = true;
            ++read;
            total += bytes.size();
            largest = std::max(largest, bytes.size());
            sink({bytes.data(),bytes.size(),0,utcNow()});
            frames.pop_front();
            ++count;
        }
        return count;
    }
    Result<CaptureStatistics> statistics() const override { return CaptureStatistics{read,dropped,!lost,lost}; }
    void close() override {}
    std::deque<std::vector<std::uint8_t>> frames;
    bool lost = false;
    std::size_t read = 0, total = 0, largest = 0, loseAt = SIZE_MAX, dropped = 0;
};
void put16(std::vector<std::uint8_t>& p,std::size_t i,unsigned n) {
    p[i]=static_cast<std::uint8_t>(n >> 8); p[i+1]=static_cast<std::uint8_t>(n);
}
void put32(std::vector<std::uint8_t>& p,std::size_t i,unsigned n) { put16(p,i,n>>16); put16(p,i+2,n); }
class Wire {
public:
    Wire(SampleCapture& src, unsigned client, unsigned server=18123) : source(src), peer(client), service(server) {}
    void send(bool fromClient, unsigned flags, const std::string& data = {}) {
        std::vector<std::uint8_t> p(44+data.size());
        p[0]=2; p[4]=0x45; put16(p,6,static_cast<unsigned>(p.size()-4)); p[12]=64; p[13]=6;
        p[16]=127; p[19]=1; p[20]=127; p[23]=1;
        put16(p,24,fromClient ? peer : service); put16(p,26,fromClient ? service : peer);
        auto& seq=fromClient ? clientSeq : serverSeq;
        put32(p,28,seq); put32(p,32,fromClient ? serverSeq : clientSeq);
        p[36]=0x50; p[37]=static_cast<std::uint8_t>(flags); put16(p,38,8192);
        std::copy(data.begin(),data.end(),p.begin()+44);
        seq+=static_cast<unsigned>(data.size())+unsigned((flags&3)!=0);
        source.frames.push_back(std::move(p));
    }
    void open() { send(true,2); send(false,18); send(true,16); }
private:
    SampleCapture& source;
    unsigned peer,service,clientSeq=100,serverSeq=800;
};
