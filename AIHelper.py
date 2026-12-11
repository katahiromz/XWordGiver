#!/usr/bin/env python3
"""
AIHelper.py
-----------
A simple CLI program for asking questions across ChatGPT / Gemini / Claude /
Grok / DeepSeek / Sakana AI / Qwen / Kimi / Mistral / Llama.

Key features:
  - Interactive mode keeps a separate conversation history per provider
  - --max-tokens / --temperature let you tune generation parameters
  - --stream enables streaming output (works in both interactive and
    single-question mode)
  - --list-models shows the models available for a provider
"""

import argparse
import math
import os
import sys

def _find_ai_models_file():
    """Look for AIModels.dat next to this script, then in the current directory."""
    candidates = [
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "AIModels.dat"),
        os.path.join(os.getcwd(), "AIModels.dat"),
    ]
    for path in candidates:
        if os.path.isfile(path):
            return path
    raise FileNotFoundError(
        "AIModels.dat が見つかりません。このスクリプトと同じフォルダに置いてください。 "
        "(AIModels.dat not found; place it next to this script.)"
    )


def _build_base_url(host, port, path, use_https):
    """Build an OpenAI-SDK base_url from PROVIDER_INFO fields.

    Strips a trailing "/chat/completions" from path so the result is the
    API root (e.g. https://api.x.ai/v1). Default ports (443/80) are omitted.
    """
    if not host:
        return None
    protocol = "https" if use_https else "http"
    try:
        port_num = int(port) if port else (443 if use_https else 80)
    except ValueError as exc:
        raise ValueError(f"Invalid port for {host}: {port}") from exc
    if not 1 <= port_num <= 65535:
        raise ValueError(f"Invalid port for {host}: {port}")
    if (use_https and port_num == 443) or (not use_https and port_num == 80):
        port_part = ""
    else:
        port_part = f":{port_num}"
    base_path = path or ""
    suffix = "/chat/completions"
    if base_path.endswith(suffix):
        base_path = base_path[: -len(suffix)]
    return f"{protocol}://{host}{port_part}{base_path}"


def _load_ai_models_dat():
    """Parse AIModels.dat and build PROVIDERS / DEFAULT_MODELS / OPENAI_COMPATIBLE_CONFIG.

    PROVIDERS is the ordered list of provider names from [PROVIDER_INFO]
    (the order they appear in the file). DEFAULT_MODELS is derived from
    the first model listed in each [MODELS:provider] section.
    OPENAI_COMPATIBLE_CONFIG is derived from [PROVIDER_INFO] rows whose
    isOpenAICompat flag is 1 (base_url is reconstructed from
    host/port/path/useHttps). Non-OpenAI-compatible providers (google /
    anthropic) are handled by dedicated SDK paths and are not entered
    into OPENAI_COMPATIBLE_CONFIG.
    """
    providers = []
    default_models = {}
    openai_compat = {}
    section = None

    with open(_find_ai_models_file(), "r", encoding="utf-8-sig") as f:
        for raw_line in f:
            line = raw_line.strip()
            if not line or line.startswith(";"):
                continue
            if line.startswith("[") and line.endswith("]"):
                section = line[1:-1]
                continue
            if section == "PROVIDER_INFO":
                key, _, value = line.partition("=")
                key = key.strip()
                fields = [f.strip() for f in value.split(",")]
                if len(fields) < 8 or not key:
                    continue
                providers.append(key)  # appearance order = display order
                api_key_env = fields[0]
                host = fields[1]
                port = fields[2]
                path = fields[3]
                is_openai_compat = fields[4] == "1"
                use_https = fields[7] == "1"
                if is_openai_compat:
                    base_url = _build_base_url(host, port, path, use_https)
                    openai_compat[key] = {
                        "api_key_env": api_key_env,
                        "base_url": base_url,
                    }
            elif section is not None and section.startswith("MODELS:"):
                provider = section[len("MODELS:"):]
                default_models.setdefault(provider, line)  # first model = default

    return providers, default_models, openai_compat


PROVIDERS, DEFAULT_MODELS, OPENAI_COMPATIBLE_CONFIG = _load_ai_models_dat()

DEFAULT_MAX_TOKENS = 1024


def _positive_tokens(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("max tokens must be positive")
    return number


def _temperature(value):
    number = float(value)
    if not math.isfinite(number) or number < 0:
        raise argparse.ArgumentTypeError("temperature must be finite and non-negative")
    return number


# --- Error message formatting (stateless, so this stays a module function) ---
def describe_error(provider: str, e: Exception) -> str:
    """Turn an SDK exception into a message that explains what likely went wrong.

    A RuntimeError (e.g. missing API key) is already clear enough on its
    own, so it's passed through as-is. For everything else, the OpenAI/
    Anthropic/Google SDKs use mostly consistent exception class names
    (AuthenticationError, RateLimitError, NotFoundError, etc.), so we
    guess the category from the class name and HTTP status code.
    """
    if isinstance(e, RuntimeError):
        return f"[{provider}] {e}"

    if isinstance(e, (ImportError, ModuleNotFoundError)):
        return f"[{provider}] Required library is not installed. Details: {e}"

    name = type(e).__name__
    status = getattr(e, "status_code", None) or getattr(e, "code", None)
    msg = str(e)

    def has(*keywords):
        return any(k in name for k in keywords) or (status and str(status) in keywords)

    if has("AuthenticationError", "PermissionDenied", "401", "403"):
        return f"[{provider}] Authentication error. Please check that your API key is correct. Details: {msg}"
    if has("RateLimitError", "429"):
        return f"[{provider}] Rate limit or quota exceeded. Please wait and try again. Details: {msg}"
    if has("NotFoundError", "404"):
        return f"[{provider}] Model or endpoint not found. Please check the model name (run --list-models {provider} to see what's available). Details: {msg}"
    if has("BadRequestError", "InvalidArgument", "400"):
        return f"[{provider}] There's a problem with the request (check parameters and model name). Details: {msg}"
    if has("APIConnectionError", "ConnectionError", "Timeout", "APITimeoutError"):
        return f"[{provider}] Connection error. Please check your network. Details: {msg}"
    if has("InternalServerError", "500", "503"):
        return f"[{provider}] Server-side error on the provider's end. Please try again later. Details: {msg}"

    return f"[{provider}] Error: {msg}"


def _build_gemini_config(temperature, max_tokens):
    """Build a Gemini generation config object only when needed."""
    if temperature is None and max_tokens is None:
        return None
    from google.genai import types

    kwargs = {}
    if temperature is not None:
        kwargs["temperature"] = temperature
    if max_tokens is not None:
        kwargs["max_output_tokens"] = max_tokens
    return types.GenerateContentConfig(**kwargs)


def _require_text(text):
    if not isinstance(text, str) or not text:
        raise RuntimeError("The provider returned no text response.")
    return text


def _require_stream(pieces):
    received = False
    for piece in pieces:
        if piece:
            received = True
            yield piece
    if not received:
        raise RuntimeError("The provider returned no text response.")


class AIClient:
    """Caches each provider's SDK client on a per-instance basis.

    Previously the Gemini client was managed as a module-level global
    singleton, which made it impossible to run multiple configurations
    (e.g. different API keys) side by side, and awkward to reuse in
    tests or as a library. Creating multiple instances of this class
    gives each one its own independent state.
    """

    def __init__(self):
        self._gemini_client = None
        self._claude_client = None
        self._openai_clients = {}  # provider -> OpenAI client

    # --- Client construction (cached per instance) ---
    def get_gemini_client(self):
        if self._gemini_client is None:
            from google import genai

            api_key = os.environ.get("GOOGLE_API_KEY")
            if not api_key:
                raise RuntimeError("Environment variable GOOGLE_API_KEY is not set.")
            self._gemini_client = genai.Client(api_key=api_key)
        return self._gemini_client

    def get_claude_client(self):
        if self._claude_client is None:
            import anthropic

            api_key = os.environ.get("ANTHROPIC_API_KEY")
            if not api_key:
                raise RuntimeError("Environment variable ANTHROPIC_API_KEY is not set.")
            self._claude_client = anthropic.Anthropic(api_key=api_key)
        return self._claude_client

    def get_openai_compatible_client(self, provider: str):
        if provider not in self._openai_clients:
            from openai import OpenAI

            config = OPENAI_COMPATIBLE_CONFIG[provider]
            if config["api_key_env"]:
                api_key = os.environ.get(config["api_key_env"])
                if not api_key:
                    raise RuntimeError(f"Environment variable {config['api_key_env']} is not set.")
            else:
                # ローカルAI等、APIキー不要なプロバイダー。SDKにはダミー値を渡す。
                # Local AI etc. that need no API key; the SDK still requires a
                # non-empty string, so pass a placeholder.
                api_key = "not-needed"

            client_kwargs = {"api_key": api_key}
            if config["base_url"]:
                client_kwargs["base_url"] = config["base_url"]
            self._openai_clients[provider] = OpenAI(**client_kwargs)
        return self._openai_clients[provider]

    # --- Gemini ---
    def create_gemini_chat_session(self, model: str, temperature=None, max_tokens=None):
        """Create a Chat session for interactive mode. History is kept inside the session."""
        client = self.get_gemini_client()
        config = _build_gemini_config(temperature, max_tokens)
        if config is not None:
            return client.chats.create(model=model, config=config)
        return client.chats.create(model=model)

    def ask_gemini_single(self, prompt: str, model: str, max_tokens=None, temperature=None) -> str:
        session = self.create_gemini_chat_session(model, temperature, max_tokens)
        response = session.send_message(prompt)
        return _require_text(response.text)

    def ask_gemini_single_stream(self, prompt: str, model: str, max_tokens=None, temperature=None):
        session = self.create_gemini_chat_session(model, temperature, max_tokens)
        yield from _require_stream(chunk.text for chunk in session.send_message_stream(prompt))

    # --- Claude ---
    def ask_claude(self, messages: list, model: str, max_tokens=None, temperature=None) -> str:
        client = self.get_claude_client()
        kwargs = {"model": model, "max_tokens": DEFAULT_MAX_TOKENS if max_tokens is None else max_tokens, "messages": messages}
        if temperature is not None:
            kwargs["temperature"] = temperature
        response = client.messages.create(**kwargs)
        return _require_text("".join(block.text for block in response.content if block.type == "text"))

    def ask_claude_stream(self, messages: list, model: str, max_tokens=None, temperature=None):
        client = self.get_claude_client()
        kwargs = {"model": model, "max_tokens": DEFAULT_MAX_TOKENS if max_tokens is None else max_tokens, "messages": messages}
        if temperature is not None:
            kwargs["temperature"] = temperature
        with client.messages.stream(**kwargs) as stream:
            yield from _require_stream(stream.text_stream)

    # --- OpenAI-compatible (chatgpt / grok / deepseek / sakana) ---
    def ask_openai_compatible(self, provider: str, messages: list, model: str, max_tokens=None, temperature=None) -> str:
        client = self.get_openai_compatible_client(provider)
        kwargs = {"model": model, "messages": messages}
        if max_tokens is not None:
            kwargs["max_tokens"] = max_tokens
        if temperature is not None:
            kwargs["temperature"] = temperature
        response = client.chat.completions.create(**kwargs)
        if not response.choices:
            raise RuntimeError("The provider returned no text response.")
        return _require_text(response.choices[0].message.content)

    def ask_openai_compatible_stream(self, provider: str, messages: list, model: str, max_tokens=None, temperature=None):
        client = self.get_openai_compatible_client(provider)
        kwargs = {"model": model, "messages": messages, "stream": True}
        if max_tokens is not None:
            kwargs["max_tokens"] = max_tokens
        if temperature is not None:
            kwargs["temperature"] = temperature
        chunks = client.chat.completions.create(**kwargs)
        yield from _require_stream(chunk.choices[0].delta.content for chunk in chunks if chunk.choices)

    # --- Single question (no history): backs --question / ask() ---
    def ask(self, provider: str, prompt: str, model: str = None, max_tokens=None, temperature=None) -> str:
        if provider not in PROVIDERS:
            raise ValueError(f"Unknown provider: {provider} (choices: {', '.join(PROVIDERS)})")
        model = model or DEFAULT_MODELS[provider]

        if provider == "google":
            return self.ask_gemini_single(prompt, model, max_tokens, temperature)
        elif provider == "anthropic":
            return self.ask_claude([{"role": "user", "content": prompt}], model, max_tokens, temperature)
        else:
            return self.ask_openai_compatible(provider, [{"role": "user", "content": prompt}], model, max_tokens, temperature)

    def ask_stream(self, provider: str, prompt: str, model: str = None, max_tokens=None, temperature=None):
        """Generator that streams the answer to a single question."""
        if provider not in PROVIDERS:
            raise ValueError(f"Unknown provider: {provider} (choices: {', '.join(PROVIDERS)})")
        model = model or DEFAULT_MODELS[provider]

        if provider == "google":
            yield from self.ask_gemini_single_stream(prompt, model, max_tokens, temperature)
        elif provider == "anthropic":
            yield from self.ask_claude_stream([{"role": "user", "content": prompt}], model, max_tokens, temperature)
        else:
            yield from self.ask_openai_compatible_stream(provider, [{"role": "user", "content": prompt}], model, max_tokens, temperature)

    # --- Model listing ---
    def list_models(self, provider: str) -> list:
        if provider == "google":
            client = self.get_gemini_client()
            return sorted(m.name.removeprefix("models/") for m in client.models.list())
        elif provider == "anthropic":
            client = self.get_claude_client()
            return sorted(m.id for m in client.models.list())
        elif provider in OPENAI_COMPATIBLE_CONFIG:
            client = self.get_openai_compatible_client(provider)
            return sorted(m.id for m in client.models.list())
        else:
            raise ValueError(f"Unknown provider: {provider} (choices: {', '.join(PROVIDERS)})")


def interactive_mode(client: AIClient, initial_provider: str, model_override: str = None,
                      max_tokens: int = None, temperature: float = None, stream: bool = False,
                      initial_question: str = None, no_logo: bool = False):
    provider = initial_provider

    # Track which model is currently in use for each provider.
    # --model (from the CLI) applies only to the initial provider;
    # every other provider starts from its own default model
    # (e.g. with --provider grok --model grok-4.6, it wouldn't make
    # sense for Claude to inherit Grok's model name after switching).
    current_models = dict(DEFAULT_MODELS)
    if model_override:
        current_models[initial_provider] = model_override

    if not no_logo:
        print("=== AI Chat CLI ===")
        print(f"Available providers: {', '.join(PROVIDERS)}")
        print(f"Current provider: {provider} (model: {current_models[provider]})")
        if stream:
            print("(Streaming output: ON)")
        print("Type 'provider:google' (etc.) to switch providers.")
        print("Type 'model:model-name' to switch the current provider's model.")
        print("Type 'model' alone to show the current model.")
        print("Type 'reset' to clear the current provider's conversation history.")
        print("Type 'models' to list the models available for the current provider.")
        print("Type 'exit' or 'quit' to leave.\n")

    # Gemini's SDK Chat session keeps history internally.
    # For every other provider, we accumulate a list of messages ourselves.
    gemini_chat_session = None
    histories = {p: [] for p in PROVIDERS if p != "google"}

    def init_gemini_chat(model_name: str):
        try:
            return client.create_gemini_chat_session(model_name, temperature, max_tokens)
        except Exception as e:
            print(describe_error("google", e))
            return None

    def ask_once(user_input: str):
        """Send one question to the current provider/model and print the answer.

        Shared by the initial --question (if any) and every subsequent line
        read from the prompt, so both paths keep contributing to the same
        conversation history.
        """
        nonlocal gemini_chat_session
        try:
            current_model = current_models[provider]

            if provider == "google":
                if gemini_chat_session is None:
                    gemini_chat_session = init_gemini_chat(current_model)
                    if gemini_chat_session is None:
                        return

                if stream:
                    print()
                    pieces = (chunk.text for chunk in gemini_chat_session.send_message_stream(user_input))
                    for text in _require_stream(pieces):
                        print(text, end="", flush=True)
                    print("\n")
                else:
                    response = gemini_chat_session.send_message(user_input)
                    print(f"\n{_require_text(response.text)}\n")
            else:
                history = histories[provider]
                messages = history + [{"role": "user", "content": user_input}]

                if stream:
                    print()
                    answer_parts = []
                    if provider == "anthropic":
                        gen = client.ask_claude_stream(messages, current_model, max_tokens, temperature)
                    else:
                        gen = client.ask_openai_compatible_stream(provider, messages, current_model, max_tokens, temperature)
                    for piece in _require_stream(gen):
                        print(piece, end="", flush=True)
                        answer_parts.append(piece)
                    print("\n")
                    answer = "".join(answer_parts)
                else:
                    if provider == "anthropic":
                        answer = client.ask_claude(messages, current_model, max_tokens, temperature)
                    else:
                        answer = client.ask_openai_compatible(provider, messages, current_model, max_tokens, temperature)
                    _require_text(answer)
                    print(f"\n{answer}\n")
                history.extend((messages[-1], {"role": "assistant", "content": answer}))

        except Exception as e:
            print(f"\n{describe_error(provider, e)}\n")

    # If a question was supplied on the command line (--question), answer it
    # first without exiting, then fall straight into the normal interactive
    # loop so the user can keep asking follow-up questions.
    if initial_question:
        print(f"[{provider} / {current_models[provider]}]")
        print(f"> {initial_question}")
        ask_once(initial_question)

    while True:
        try:
            user_input = input(f"[{provider} / {current_models[provider]}] [READY]").strip()
        except (EOFError, KeyboardInterrupt):
            print("\nExiting.")
            break

        if not user_input:
            continue

        if user_input.lower() in ("exit", "quit"):
            print("Exiting.")
            break

        if user_input.lower() == "reset":
            if provider == "google":
                new_session = init_gemini_chat(current_models["google"])
                if new_session is None:
                    continue
                gemini_chat_session = new_session
            else:
                histories[provider] = []
            print(f"-> Cleared conversation history for {provider}.\n")
            continue

        if user_input.lower() == "model":
            print(f"-> Current model ({provider}): {current_models[provider]}\n")
            continue

        if user_input.lower().startswith("model:"):
            new_model = user_input.split(":", 1)[1].strip()
            if not new_model:
                print("-> Please specify a model name (e.g. model:gpt-4o)\n")
                continue

            if new_model == current_models[provider]:
                print(f"-> Current model ({provider}): {new_model}\n")
                continue

            if provider == "google":
                # Gemini ties the model to the session, so switching models
                # also resets the conversation history.
                new_session = init_gemini_chat(new_model)
                if new_session is None:
                    continue
                gemini_chat_session = new_session
            current_models[provider] = new_model
            print(f"-> Switched {provider}'s model to {new_model}.")
            if provider == "google":
                print("   (Switching Gemini's model also resets its conversation history)")
            print()
            continue

        if user_input.lower() == "models":
            try:
                models = client.list_models(provider)
                print(f"-> Models available for {provider} ({len(models)}):")
                for m in models:
                    print(f"   - {m}")
                print()
            except Exception as e:
                print(f"\n{describe_error(provider, e)}\n")
            continue

        if user_input.lower().startswith("provider:"):
            new_provider = user_input.split(":", 1)[1].strip().lower()
            if new_provider in PROVIDERS:
                provider = new_provider
                print(f"-> Switched to provider {provider} (model: {current_models[provider]}).\n")
            else:
                print(f"-> Unknown provider (choices: {', '.join(PROVIDERS)})\n")
            continue

        ask_once(user_input)


def main():
    parser = argparse.ArgumentParser(description="A CLI for switching between ChatGPT / Gemini / Claude / Grok / DeepSeek / Sakana AI / Qwen / Kimi / Mistral / Llama")
    parser.add_argument(
        "--provider", "-p",
        choices=PROVIDERS,
        default="google",
        help="Which AI provider to use (default: google)",
    )
    parser.add_argument(
        "--model", "-m",
        default=None,
        help="Model name to use",
    )
    parser.add_argument(
        "--question", "-q",
        default=None,
        help="The question to ask",
    )
    parser.add_argument(
        "--max-tokens",
        type=_positive_tokens,
        default=None,
        help=f"Positive maximum output tokens (default: {DEFAULT_MAX_TOKENS})",
    )
    parser.add_argument(
        "--temperature",
        type=_temperature,
        default=None,
        help="Finite, non-negative sampling temperature (roughly 0.0-2.0; if unset, each provider's default is used)",
    )
    parser.add_argument(
        "--stream",
        action="store_true",
        help="Stream the response as it's generated",
    )
    parser.add_argument(
        "--list-models",
        nargs="?",
        const="all",
        default=None,
        metavar="PROVIDER",
        choices=PROVIDERS + ["all"],
        help="List available models and exit. Omit the provider to list all of them.",
    )
    parser.add_argument(
        "--no-logo",
        action="store_true",
        help="Suppress the startup banner and usage hints",
    )
    args = parser.parse_args()

    client = AIClient()

    if args.list_models:
        targets = PROVIDERS if args.list_models == "all" else [args.list_models]
        exit_code = 0
        for p in targets:
            try:
                models = client.list_models(p)
                print(f"=== {p} ({len(models)}) ===")
                for m in models:
                    print(f"  - {m}")
            except Exception as e:
                print(describe_error(p, e), file=sys.stderr)
                exit_code = 1
        sys.exit(exit_code)

    # --question no longer exits the process after answering: it just
    # supplies the first question, and the program then keeps running so
    # further questions can be asked interactively.
    interactive_mode(client, args.provider, args.model, args.max_tokens, args.temperature, args.stream,
                      initial_question=args.question, no_logo=args.no_logo)


if __name__ == "__main__":
    main()
