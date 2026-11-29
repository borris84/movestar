# A real AllStarLink 3 node (Asterisk + app_rpt) from the official repository,
# used only as a local test target. It is never connected to the AllStarLink
# network.
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y ca-certificates curl && rm -rf /var/lib/apt/lists/*
RUN curl -fsSL -o /tmp/repo.deb https://repo.allstarlink.org/public/asl-apt-repos.deb12_all.deb \
 && apt-get install -y /tmp/repo.deb && apt-get update \
 && (printf '#!/bin/sh\nexit 101\n' > /usr/sbin/policy-rc.d; chmod +x /usr/sbin/policy-rc.d) \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      asl3-asterisk asl3-asterisk-config asl3-asterisk-modules \
 && rm -rf /var/lib/apt/lists/*
COPY setup.sh /setup.sh
RUN sh /setup.sh
CMD ["asterisk", "-f", "-g"]
