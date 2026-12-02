import unittest


class First(unittest.TestCase):
    def test_a(self):
        pass

    def test_b(self):
        pass

    def test_c(self):
        pass


class Shared(unittest.TestCase):
    """A class with its own set-up: dealt to one worker whole, its set-up run once there."""
    calls = 0

    @classmethod
    def setUpClass(cls):
        cls.calls += 1

    def test_once_a(self):
        self.assertEqual(type(self).calls, 1)

    def test_once_b(self):
        self.assertEqual(type(self).calls, 1)
