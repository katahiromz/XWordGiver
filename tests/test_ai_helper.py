import contextlib
import importlib
import io
import sys
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch


MODULES = [importlib.import_module(name) for name in ("AIHelper", "AIHelper_ja")]


def interactive(module, client, inputs, provider="openai", prompts=None, **kwargs):
    output = io.StringIO()
    remaining = iter(inputs)

    def read(prompt):
        if prompts is not None:
            prompts.append(prompt)
        return next(remaining)

    with patch("builtins.input", side_effect=read), contextlib.redirect_stdout(output):
        module.interactive_mode(client, provider, no_logo=True, **kwargs)
    return output.getvalue()


class AIHelperTests(unittest.TestCase):
    def test_invalid_cli_generation_parameters_are_rejected(self):
        for module in MODULES:
            for option, value in (("--max-tokens", "0"), ("--max-tokens", "-1"),
                                  ("--temperature", "nan"), ("--temperature", "inf"),
                                  ("--temperature", "-0.1")):
                with self.subTest(module=module.__name__, option=option, value=value):
                    with patch.object(sys, "argv", [module.__name__, option, value]), \
                         contextlib.redirect_stderr(io.StringIO()), \
                         self.assertRaises(SystemExit) as error:
                        module.main()
                    self.assertEqual(error.exception.code, 2)

            self.assertEqual(module._positive_tokens("1"), 1)
            self.assertEqual(module._temperature("0"), 0)
            self.assertEqual(module._temperature("2"), 2)

    def test_invalid_endpoint_ports_are_not_silently_replaced(self):
        for module in MODULES:
            for port in ("oops", "0", "-1", "65536"):
                with self.subTest(module=module.__name__, port=port):
                    with self.assertRaisesRegex(ValueError, "Invalid port"):
                        module._build_base_url("localhost", port, "/v1/chat/completions", False)
            self.assertEqual(module._build_base_url("localhost", "11434", "/v1/chat/completions", False),
                             "http://localhost:11434/v1")
            self.assertEqual(module._build_base_url("example.com", "", "/v1/chat/completions", True),
                             "https://example.com/v1")

    def test_failed_requests_do_not_pollute_history(self):
        for module in MODULES:
            for stream in (False, True):
                with self.subTest(module=module.__name__, stream=stream):
                    client = Mock()
                    calls = []

                    def reply(provider, messages, *args):
                        calls.append(list(messages))
                        if len(calls) == 2:
                            if stream:
                                def partial():
                                    yield "partial"
                                    raise RuntimeError("request failed")
                                return partial()
                            raise RuntimeError("request failed")
                        return iter(["ok"]) if stream else "ok"

                    client.ask_openai_compatible.side_effect = reply
                    client.ask_openai_compatible_stream.side_effect = reply
                    interactive(module, client, ["first", "failed", "next", "exit"], stream=stream)
                    self.assertEqual(calls[-1], [
                        {"role": "user", "content": "first"},
                        {"role": "assistant", "content": "ok"},
                        {"role": "user", "content": "next"},
                    ])

    def test_openai_stream_accepts_usage_chunks_without_choices(self):
        for module in MODULES:
            with self.subTest(module=module.__name__):
                client = module.AIClient()
                chunks = [
                    SimpleNamespace(choices=[]),
                    SimpleNamespace(choices=[SimpleNamespace(delta=SimpleNamespace(content="answer"))]),
                    SimpleNamespace(choices=[]),
                ]
                client.get_openai_compatible_client = Mock(return_value=SimpleNamespace(
                    chat=SimpleNamespace(completions=SimpleNamespace(create=Mock(return_value=chunks)))))
                self.assertEqual(list(client.ask_openai_compatible_stream("openai", [], "model")), ["answer"])
                client.get_openai_compatible_client().chat.completions.create.return_value = [chunks[0]]
                with self.assertRaises(RuntimeError):
                    list(client.ask_openai_compatible_stream("openai", [], "model"))

    def test_missing_nonstream_text_is_an_error(self):
        for module in MODULES:
            with self.subTest(module=module.__name__):
                client = module.AIClient()
                create = Mock()
                client.get_openai_compatible_client = Mock(return_value=SimpleNamespace(
                    chat=SimpleNamespace(completions=SimpleNamespace(create=create))))
                for choices in ([], [SimpleNamespace(message=SimpleNamespace(content=None))]):
                    create.return_value = SimpleNamespace(choices=choices)
                    with self.assertRaises(RuntimeError):
                        client.ask_openai_compatible("openai", [], "model")
                client.create_gemini_chat_session = Mock(return_value=SimpleNamespace(
                    send_message=Mock(return_value=SimpleNamespace(text=None))))
                with self.assertRaises(RuntimeError):
                    client.ask_gemini_single("question", "model")
                client.get_claude_client = Mock(return_value=SimpleNamespace(
                    messages=SimpleNamespace(create=Mock(return_value=SimpleNamespace(content=[])))))
                with self.assertRaises(RuntimeError):
                    client.ask_claude([], "model")

    def test_empty_stream_does_not_create_assistant_history(self):
        for module in MODULES:
            with self.subTest(module=module.__name__):
                client = Mock()
                calls = []

                def reply(provider, messages, *args):
                    calls.append(list(messages))
                    return iter([]) if len(calls) == 1 else iter(["ok"])

                client.ask_openai_compatible_stream.side_effect = reply
                output = interactive(module, client, ["empty", "next", "exit"], stream=True)
                self.assertIn("[openai]", output)
                self.assertEqual(calls[-1], [{"role": "user", "content": "next"}])
                with self.assertRaises(RuntimeError):
                    list(module._require_stream([None, ""]))

    def test_failed_gemini_initialization_is_reported_once(self):
        for module in MODULES:
            with self.subTest(module=module.__name__):
                client = Mock()
                client.create_gemini_chat_session.side_effect = RuntimeError("unavailable")
                output = interactive(module, client, ["question", "exit"], provider="google")
                self.assertEqual(client.create_gemini_chat_session.call_count, 1)
                self.assertEqual(output.count("unavailable"), 1)
                self.assertNotIn("NoneType", output)

    def test_failed_gemini_reset_keeps_existing_session(self):
        for module in MODULES:
            with self.subTest(module=module.__name__):
                session = SimpleNamespace(send_message=Mock(return_value=SimpleNamespace(text="ok")))
                client = Mock()
                client.create_gemini_chat_session.side_effect = [session, RuntimeError("unavailable")]
                output = interactive(module, client, ["first", "reset", "next", "exit"], provider="google")
                self.assertEqual(session.send_message.call_count, 2)
                self.assertEqual(client.create_gemini_chat_session.call_count, 2)
                self.assertIn("unavailable", output)
                self.assertNotIn("Cleared conversation history", output)
                self.assertNotIn("会話履歴をクリアしました", output)

    def test_failed_gemini_model_switch_keeps_model_and_session(self):
        for module in MODULES:
            with self.subTest(module=module.__name__):
                session = SimpleNamespace(send_message=Mock(return_value=SimpleNamespace(text="ok")))
                client = Mock()
                client.create_gemini_chat_session.side_effect = [session, RuntimeError("unavailable")]
                prompts = []
                output = interactive(module, client, ["first", "model:new-model", "next", "exit"],
                                     provider="google", model_override="old-model", prompts=prompts)
                self.assertEqual(session.send_message.call_count, 2)
                self.assertEqual(client.create_gemini_chat_session.call_count, 2)
                self.assertIn("old-model", prompts[2])
                self.assertNotIn("new-model", prompts[2])
                self.assertIn("unavailable", output)
                self.assertNotIn("Switched google's model", output)
                self.assertNotIn("のモデルを new-model に切り替えました", output)

    def test_selecting_same_gemini_model_preserves_session(self):
        for module in MODULES:
            with self.subTest(module=module.__name__):
                session = SimpleNamespace(send_message=Mock(return_value=SimpleNamespace(text="ok")))
                client = Mock()
                client.create_gemini_chat_session.return_value = session
                model = module.DEFAULT_MODELS["google"]
                interactive(module, client, ["first", "model:" + model, "next", "exit"], provider="google")
                self.assertEqual(session.send_message.call_count, 2)
                client.create_gemini_chat_session.assert_called_once()

    def test_successful_gemini_reset_and_model_switch_use_new_sessions(self):
        for module in MODULES:
            with self.subTest(module=module.__name__):
                sessions = [SimpleNamespace(send_message=Mock(return_value=SimpleNamespace(text="ok")))
                            for _ in range(3)]
                client = Mock()
                client.create_gemini_chat_session.side_effect = sessions
                prompts = []
                interactive(module, client, ["first", "reset", "second", "model:new-model", "third", "exit"],
                            provider="google", model_override="old-model", prompts=prompts)
                for session in sessions:
                    session.send_message.assert_called_once()
                self.assertEqual(client.create_gemini_chat_session.call_count, 3)
                self.assertIn("new-model", prompts[-1])


if __name__ == "__main__":
    unittest.main()
