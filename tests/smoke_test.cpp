#include <gtest/gtest.h>
#include <fpdfview.h>

#include "app/version.hpp"

TEST(Smoke, VersionIsSet) { EXPECT_EQ(mcc::version(), "0.1.0"); }

TEST(Smoke, PdfiumInitialises) {
  FPDF_InitLibrary();
  FPDF_DestroyLibrary();
  SUCCEED();
}
