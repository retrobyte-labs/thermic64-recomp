FROM python:3.12-slim
WORKDIR /app
COPY thermic64_relay.py /app/thermic64_relay.py
EXPOSE 46464/udp
ENTRYPOINT ["python3", "-u", "/app/thermic64_relay.py", "--host", "0.0.0.0", "--port", "46464"]
