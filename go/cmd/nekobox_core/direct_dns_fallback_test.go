package main

import (
	"context"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/miekg/dns"
	box "github.com/sagernet/sing-box"
	"github.com/sagernet/sing-box/adapter"
	C "github.com/sagernet/sing-box/constant"
	boxdns "github.com/sagernet/sing-box/dns"
	"github.com/sagernet/sing-box/include"
	"github.com/sagernet/sing-box/log"
	"github.com/sagernet/sing-box/option"
	J "github.com/sagernet/sing/common/json"
	"github.com/sagernet/sing/service"
)

const directDNSFixture = `{
 "direct_dns_fallback":true,
 "log":{"disabled":true},
 "outbounds":[{"type":"direct","tag":"direct"},{"type":"direct","tag":"proxy"}],
 "dns":{"independent_cache":true,"servers":[
 {"tag":"dns-remote","address_resolver":"dns-local","strategy":"ipv4_only","address":"https://1.1.1.1/dns-query","detour":"proxy"},
 {"tag":"dns-direct","address_resolver":"dns-local","strategy":"ipv4_only","address":"https://1.1.1.1/dns-query","detour":"direct"},
 {"tag":"dns-local","address":"local","detour":"direct"}],
 "rules":[{"domain_suffix":[".direct.test"],"server":"dns-direct"}]}}`

func directFixture(t *testing.T, ctx context.Context, raw string) option.Options {
	t.Helper()
	data, err := transformConfigBytes([]byte(raw))
	if err != nil {
		t.Fatal(err)
	}
	data, enabled, err := extractCoreFlag(data, "direct_dns_fallback")
	if err != nil {
		t.Fatal(err)
	}
	opts, err := J.UnmarshalExtendedContext[option.Options](ctx, data)
	if err != nil {
		t.Fatal(err)
	}
	if enabled {
		enableDirectDNSFallback(ctx, opts.DNS)
	}
	return opts
}

func TestDirectDNSFallbackScope(t *testing.T) {
	for _, change := range [][2]string{
		{`"direct_dns_fallback":true`, `"direct_dns_fallback":false`},
		{`"direct_dns_fallback":true,`, ""},
		{`"address":"local"`, `"address":"10.0.0.53"`},
		{"1.1.1.1/", "9.9.9.9/"},
		{"dns-query", "custom"},
		{`"detour":"direct"`, `"detour":"proxy"`},
		{`"independent_cache":true`, `"independent_cache":false`},
	} {
		opts := directFixture(t, include.Context(context.Background()), strings.ReplaceAll(directDNSFixture, change[0], change[1]))
		for _, s := range opts.DNS.Servers {
			if s.Type == directDNSType {
				t.Fatalf("unexpected fallback for %v", change)
			}
		}
	}
	for _, err := range []error{nil, context.Canceled, x509.UnknownAuthorityError{}, errors.New("bad DNS reply"),
		&net.OpError{Op: "dial", Net: "tcp", Err: x509.UnknownAuthorityError{}}} {
		if directDNSUnavailable(err) {
			t.Fatalf("unsafe downgrade for %v", err)
		}
	}
}

// Only the test resolver replaces the OS backend. The real sing-box transport
// manager, HTTPS stack, DNS rules and cache run without any TUN or public DNS.
type fixtureLocalDNS struct {
	boxdns.TransportAdapter
	calls atomic.Int32
}

func (l *fixtureLocalDNS) Start(adapter.StartStage) error { return nil }
func (l *fixtureLocalDNS) Close() error                   { return nil }
func (l *fixtureLocalDNS) Reset()                         {}
func (l *fixtureLocalDNS) Exchange(ctx context.Context, q *dns.Msg) (*dns.Msg, error) {
	l.calls.Add(1)
	if q.Question[0].Name == "broken.direct.test." {
		<-ctx.Done()
		return nil, ctx.Err()
	}
	if !strings.HasSuffix(q.Question[0].Name, ".direct.test.") {
		return nil, errors.New("private lookup sent to local DNS")
	}
	return fixtureA(q, 2), nil
}

func fixtureA(q *dns.Msg, n byte) *dns.Msg {
	answer := new(dns.Msg).SetReply(q)
	answer.Answer = []dns.RR{&dns.A{Hdr: dns.RR_Header{Name: q.Question[0].Name, Rrtype: dns.TypeA, Class: dns.ClassINET, Ttl: 600}, A: net.IPv4(192, 0, 2, n)}}
	return answer
}

func TestDirectDNSFallbackLoopback(t *testing.T) {
	var attempts atomic.Int32
	probe := make(chan struct{}, 2)
	release := make(chan struct{})
	peer := httptest.NewUnstartedServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		attempts.Add(1)
		b, err := io.ReadAll(r.Body)
		var q dns.Msg
		if err != nil || q.Unpack(b) != nil {
			t.Error("invalid DoH request")
			return
		}
		answer := fixtureA(&q, 1)
		switch q.Question[0].Name {
		case "recovery.direct.test.":
			probe <- struct{}{}
			select {
			case <-release:
			case <-r.Context().Done():
				return
			}
		case "silent.direct.test.":
			select {
			case <-r.Context().Done():
			case <-time.After(4 * time.Second):
			}
			return
		case "absent.direct.test.":
			answer = new(dns.Msg).SetRcode(&q, dns.RcodeNameError)
		}
		payload, _ := answer.Pack()
		w.Header().Set("Content-Type", "application/dns-message")
		_, _ = w.Write(payload)
	}))
	peer.EnableHTTP2 = true
	peer.StartTLS()
	defer peer.Close()
	ctx := include.Context(context.Background())
	opts := directFixture(t, ctx, directDNSFixture)
	if opts.DNS.Servers[1].Type != directDNSType || opts.DNS.Servers[0].Type != C.DNSTypeHTTPS {
		t.Fatal("wrong resolver selected")
	}
	for _, s := range opts.DNS.Servers[:2] {
		o := s.Options.(*option.RemoteHTTPSDNSServerOptions)
		o.Server = "127.0.0.1"
		o.ServerPort = uint16(peer.Listener.Addr().(*net.TCPAddr).Port)
		o.TLS = &option.OutboundTLSOptions{Certificate: []string{string(pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: peer.Certificate().Raw}))}}
	}
	local := &fixtureLocalDNS{TransportAdapter: boxdns.NewTransportAdapter(C.DNSTypeLocal, "dns-local", nil)}
	reg := service.FromContext[adapter.DNSTransportRegistry](ctx).(*boxdns.TransportRegistry)
	boxdns.RegisterTransport(reg, C.DNSTypeLocal, func(context.Context, log.ContextLogger, string, option.LocalDNSServerOptions) (adapter.DNSTransport, error) {
		return local, nil
	})
	instance, err := box.New(box.Options{Context: ctx, Options: opts})
	if err != nil {
		t.Fatal(err)
	}
	defer instance.Close()
	if err = instance.Start(); err != nil {
		t.Fatal(err)
	}
	router := service.FromContext[adapter.DNSRouter](ctx)
	managed, _ := service.FromContext[adapter.DNSTransportManager](ctx).Transport("dns-direct")
	d := managed.(*directDNS)
	if d.LegacyStrategy() != C.DomainStrategyIPv4Only {
		t.Fatal("lost IPv4 preference")
	}
	ask := func(name string, want byte) {
		t.Helper()
		q := new(dns.Msg).SetQuestion(name, dns.TypeA)
		answer, err := router.Exchange(ctx, q, adapter.DNSQueryOptions{})
		if err != nil {
			t.Fatal(name, err)
		}
		if want == 0 && answer.Rcode == dns.RcodeNameError {
			return
		}
		if len(answer.Answer) != 1 || !answer.Answer[0].(*dns.A).A.Equal(net.IPv4(192, 0, 2, want)) {
			t.Fatalf("%s unexpected response %v", name, answer)
		}
		if want == 2 && answer.Answer[0].Header().Ttl > 30 {
			t.Fatal("long TTL from fallback")
		}
	}
	ask("healthy.direct.test.", 1)
	ask("absent.direct.test.", 0)
	if local.calls.Load() != 0 {
		t.Fatal("healthy DNS leaked")
	}
	start := time.Now()
	ask("silent.direct.test.", 2)
	t.Logf("silent DoH -> local in %s", time.Since(start))
	if time.Since(start) > 3*time.Second {
		t.Fatal("waited for full timeout")
	}
	ask("next.direct.test.", 2)
	if attempts.Load() != 3 || local.calls.Load() != 2 {
		t.Fatal("cooldown failed")
	}
	ask("next.direct.test.", 2)
	if local.calls.Load() != 2 {
		t.Fatal("direct cache missed")
	}
	ask("proxy.test.", 1)
	if attempts.Load() != 4 || local.calls.Load() != 2 {
		t.Fatal("VPN queries exposed")
	}
	canceled, cancel := context.WithCancel(ctx)
	cancel()
	if _, err := d.Exchange(canceled, new(dns.Msg).SetQuestion("cancel.direct.test.", dns.TypeA)); !errors.Is(err, context.Canceled) || local.calls.Load() != 2 {
		t.Fatal("canceled lookup reached local DNS")
	}
	if os.Getenv("GREENRHYTHM_TEST_DNS_REALTIME") == "1" {
		time.Sleep(directDNSRetry + 100*time.Millisecond)
	} else {
		d.mu.Lock()
		d.retryAt = time.Now().Add(-time.Second)
		d.mu.Unlock()
	}
	done := make(chan error, 1)
	go func() {
		answer, err := d.Exchange(ctx, new(dns.Msg).SetQuestion("recovery.direct.test.", dns.TypeA))
		if err == nil && (len(answer.Answer) != 1 || !answer.Answer[0].(*dns.A).A.Equal(net.IPv4(192, 0, 2, 1))) {
			err = errors.New("recovery probe did not use HTTPS")
		}
		done <- err
	}()
	select {
	case <-probe:
	case <-time.After(2 * time.Second):
		t.Fatal("no recovery probe")
	}
	ask("concurrent.direct.test.", 2)
	close(release)
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	ask("again.direct.test.", 1)
	if attempts.Load() != 6 || local.calls.Load() != 3 {
		t.Fatal("no automatic return to DoH")
	}
	t.Logf("recovered after %s including initial timeout", time.Since(start))

	d.mu.Lock()
	d.retryAt = time.Now().Add(directDNSRetry)
	d.mu.Unlock()
	_, err = d.Exchange(ctx, new(dns.Msg).SetQuestion("broken.direct.test.", dns.TypeA))
	if !errors.Is(err, context.DeadlineExceeded) {
		t.Fatal("missing local timeout", err)
	}
	ask("after-outage.direct.test.", 1)
}
