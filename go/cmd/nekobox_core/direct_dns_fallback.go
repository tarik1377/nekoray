package main

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"io"
	"net"
	"sync"
	"time"

	"github.com/miekg/dns"
	"github.com/sagernet/sing-box/adapter"
	C "github.com/sagernet/sing-box/constant"
	boxdns "github.com/sagernet/sing-box/dns"
	"github.com/sagernet/sing-box/dns/transport"
	"github.com/sagernet/sing-box/log"
	"github.com/sagernet/sing-box/option"
	"github.com/sagernet/sing/service"
)

const (
	directDNSBudget = 1200 * time.Millisecond
	localDNSBudget  = 2 * time.Second
	directDNSRetry  = 30 * time.Second
	directDNSType   = "greenrhythm-direct-https"
)

// The GUI opts in only for its generated scheme. Check the parsed options too:
// proxy DNS often uses the same IP, and dns-local may be overridden by the user.
func enableDirectDNSFallback(ctx context.Context, cfg *option.DNSOptions) {
	if cfg == nil || !cfg.IndependentCache {
		return
	}
	var direct *option.DNSServerOptions
	var local bool
	for i := range cfg.Servers {
		s := &cfg.Servers[i]
		switch s.Tag {
		case "dns-local":
			o, ok := s.Options.(*option.LocalDNSServerOptions)
			local = ok && s.Type == C.DNSTypeLocal && o.Detour == "direct"
		case "dns-direct":
			o, ok := s.Options.(*option.RemoteHTTPSDNSServerOptions)
			if ok && s.Type == C.DNSTypeHTTPS && o.Legacy && o.LegacyAddressResolver == "dns-local" &&
				o.Detour == "direct" && o.Server == "1.1.1.1" && o.ServerPort == 0 && o.Path == "" {
				direct = s
			}
		}
	}
	registry, ok := service.FromContext[adapter.DNSTransportRegistry](ctx).(*boxdns.TransportRegistry)
	if direct != nil && local && ok {
		boxdns.RegisterTransport(registry, directDNSType, newDirectDNS)
		direct.Type = directDNSType
	}
}

type directDNS struct {
	adapter.DNSTransport
	adapter.LegacyDNSTransport
	manager adapter.DNSTransportManager
	logger  log.ContextLogger
	mu      sync.Mutex
	retryAt time.Time
	probing bool
}

func newDirectDNS(ctx context.Context, logger log.ContextLogger, tag string, opts option.RemoteHTTPSDNSServerOptions) (adapter.DNSTransport, error) {
	primary, err := transport.NewHTTPS(ctx, logger, tag, opts)
	if err != nil {
		return nil, err
	}
	return &directDNS{DNSTransport: primary, LegacyDNSTransport: primary.(adapter.LegacyDNSTransport),
		manager: service.FromContext[adapter.DNSTransportManager](ctx), logger: logger}, nil
}

func (d *directDNS) Reset() {
	d.mu.Lock()
	d.retryAt = time.Time{}
	d.probing = false
	d.mu.Unlock()
	d.DNSTransport.Reset()
}

func (d *directDNS) Exchange(ctx context.Context, query *dns.Msg) (*dns.Msg, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	// Only one live request probes recovery. No background traffic, no
	// parallel disclosure of healthy DoH lookups to the local network.
	d.mu.Lock()
	previous := d.retryAt
	if !previous.IsZero() {
		if d.probing || time.Now().Before(previous) {
			d.mu.Unlock()
			return d.exchangeLocal(ctx, query, previous)
		}
		d.probing = true
	}
	d.mu.Unlock()

	bounded, cancel := context.WithTimeout(ctx, directDNSBudget)
	response, err := d.DNSTransport.Exchange(bounded, query)
	cancel()
	failed := ctx.Err() == nil && directDNSUnavailable(err)
	d.mu.Lock()
	if previous == d.retryAt {
		d.probing = false
		if failed {
			d.retryAt = time.Now().Add(directDNSRetry)
			if previous.IsZero() {
				d.logger.Warn("1.1.1.1 недоступен. Прямые DNS-запросы временно идут через локальный DNS")
			}
		} else if ctx.Err() == nil && !previous.IsZero() {
			d.retryAt = time.Time{}
			if err == nil {
				d.logger.Info("Прямые DNS-запросы снова идут через 1.1.1.1")
			}
		}
	}
	retryAt := d.retryAt
	d.mu.Unlock()
	if !failed {
		return response, err
	}
	return d.exchangeLocal(ctx, query, retryAt)
}

// Never downgrade on certificate errors, DNS answers (including NXDOMAIN),
// malformed responses or cancellation of the caller.
func directDNSUnavailable(err error) bool {
	var cert *tls.CertificateVerificationError
	var unknown x509.UnknownAuthorityError
	if err == nil || errors.Is(err, context.Canceled) || errors.As(err, &cert) || errors.As(err, &unknown) {
		return false
	}
	var op *net.OpError
	var timeout net.Error
	return errors.Is(err, context.DeadlineExceeded) || errors.Is(err, io.EOF) ||
		errors.Is(err, io.ErrUnexpectedEOF) || errors.As(err, &op) && op.Net != "tls" && (op.Op == "dial" || op.Op == "read" || op.Op == "write") ||
		errors.As(err, &timeout) && timeout.Timeout()
}

func (d *directDNS) exchangeLocal(ctx context.Context, query *dns.Msg, retryAt time.Time) (*dns.Msg, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	// Use the existing local transport, never the DNS router (which would
	// match dns-direct again). It owns the platform DNS and TUN exclusions.
	local, ok := d.manager.Transport("dns-local")
	if !ok || local.Type() != C.DNSTypeLocal {
		return nil, errors.New("local DNS unavailable")
	}
	bounded, cancel := context.WithTimeout(ctx, localDNSBudget)
	response, err := local.Exchange(bounded, query)
	cancel()
	if ctx.Err() == nil && (err != nil || response == nil || response.Rcode == dns.RcodeServerFailure || response.Rcode == dns.RcodeRefused) {
		// Don't pin clients to a broken router for the whole cooldown.
		d.mu.Lock()
		if !d.probing && d.retryAt == retryAt && !retryAt.IsZero() {
			d.retryAt = time.Now()
		}
		d.mu.Unlock()
	}
	if err != nil || response == nil {
		return nil, errors.Join(errors.New("local DNS fallback failed"), err)
	}
	// sing-box caches this under dns-direct. Bound negative and positive
	// answers alike so a long router TTL cannot mask DoH recovery.
	const limit = uint32(directDNSRetry / time.Second)
	for _, section := range [][]dns.RR{response.Answer, response.Ns, response.Extra} {
		for _, rr := range section {
			if rr.Header().Rrtype != dns.TypeOPT && rr.Header().Ttl > limit {
				rr.Header().Ttl = limit
			}
			if soa, ok := rr.(*dns.SOA); ok && soa.Minttl > limit {
				soa.Minttl = limit
			}
		}
	}
	return response, nil
}
