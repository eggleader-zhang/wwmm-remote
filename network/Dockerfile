FROM golang:1.27-alpine AS build
WORKDIR /src
COPY go.mod go.sum ./
RUN go mod download && go mod verify
COPY cmd/wwmm-hub ./cmd/wwmm-hub
COPY internal/hub ./internal/hub
COPY internal/protocol ./internal/protocol
RUN mkdir /data && CGO_ENABLED=0 go build -mod=readonly -trimpath -ldflags="-s -w" -o /wwmm-hub ./cmd/wwmm-hub

FROM scratch
COPY --from=build /wwmm-hub /wwmm-hub
COPY --from=build --chown=65532:65532 /data /data
USER 65532:65532
WORKDIR /data
ENTRYPOINT ["/wwmm-hub"]
CMD ["-listen", ":8443", "-cert", "/tls/fullchain.pem", "-key", "/tls/privkey.pem", "serve"]
